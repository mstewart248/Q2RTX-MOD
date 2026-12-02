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
// dynamiclights.c -- the rerelease's dynamic_light entity
//
// 870 of these are placed across the 70 non-N64 maps and they are the actual
// lighting of the rerelease's levels - without them the maps are lit only by
// whatever emissive materials happen to exist, which is why they look dark.
//
// They are handled entirely on the client, out of the BSP entity lump, for two
// reasons: they are static (only 36 of the 870 even carry a targetname) and the
// path tracer already has exactly the light types they need. A dynamic_light is
// a spotlight when it targets an aim entity and a point light otherwise, which
// is V_AddSpotLight and V_AddSphereLight respectively. Nothing new is needed in
// the renderer and nothing goes over the wire.
//
// The keys, measured across every map rather than assumed:
//
//   shadowlightradius             99%  reach of the light, 256..2048
//   target                        87%  aim entity, an info_notnull 20-30 units
//                                      away - this is a DIRECTION marker, and
//                                      it is present on directional lights that
//                                      have no cone angle of their own
//   shadowlightintensity          87%  brightness multiplier, mostly 1..2
//   shadowlightconeangle          51%  full cone angle in degrees, 10..120
//   _color                        42%  linear rgb, already 0..1
//   shadowlightstyle               9%  classic light style index
//   volumetric_scale                -  NOT an id key, ours. How much this
//                                      light scatters into the fog relative
//                                      to how much it lights surfaces, i.e.
//                                      RTX Remix's per-light volumetric-
//                                      RadianceScale. Absent leaves the light
//                                      on the pt_fog_scale_dynamic default.
//   shadowlightresolution         51%  shadow map size - meaningless to a path
//                                      tracer, ignored
//   shadowlightstart/endfadedistance    a renderer LOD, ignored (see below)
//
// A Quake III Arena map's point lights (classname "light", cl.bsp->q3 only)
// join them the same way. Its compiler baked them into lightmaps the path
// tracer does not use, so here they are candidates for the light editor like
// any dynamic_light. Their keys:
//
//   light / _light     intensity, default 300 - q3map lights 7500 * this / d^2
//   _color             0..1
//   target             aim entity: a spotlight
//   radius             a spotlight's radius AT its target, default 64 - which
//                      with the distance to the target makes the cone
//
// A Doom 3 map's fill lights - its light entities that no glowing surface
// stands for (bsp_d3.c) - come in the same way, written as Quake III's: a
// light of radius r as "light" r^2 * 32 / 7500, so its reach here is r.
// Dormant, as the rest: lit by cl_dynamic_lights or the light editor.
//

#include "client.h"

// cdynamiclight_t lives in client.h now, because the light editor adopts these
// and has to see them. Read the comment on the typedef there first.

static cdynamiclight_t  *cl_dynamiclights;
static int              cl_num_dynamiclights;

// Read-only-ish access for lightedit.c. It writes only the ov_* fields and
// `adopted`; everything else is this file's, parsed from the BSP.
int CL_NumDynamicLights(void)
{
    return cl_num_dynamiclights;
}

cdynamiclight_t *CL_GetDynamicLight(int index)
{
    if (index < 0 || index >= cl_num_dynamiclights)
        return NULL;

    return &cl_dynamiclights[index];
}

static cvar_t   *cl_dynamic_lights;
static cvar_t   *cl_dynamic_light_scale;
static cvar_t   *cl_dynamic_light_cone;
static cvar_t   *cl_dynamic_lights_exclude;

// Whether the current map is on the exclusion list. Recomputed on map load and
// whenever the list itself changes, so the cvar can be edited live.
static bool     cl_dynamiclights_excluded;

// the radius of the emitter itself, not of its reach; this is what softens the
// shadow edge. V_AddLight uses 10 for an ordinary point light, so do the same.
#define DLIGHT_EMITTER_RADIUS   10.0f

// A Quake 1 light's brightness on the light editor's scale per "light" squared:
// QuakeSpasm-RTX's sphere light (5.073e-4 x light^2) x 1/40 over lightedit's
// 2000 / (255 x 25), so the usual "light 300" is 3.64 - what tools/q1matdev.py
// writes, and what LE_Q1EntityLights gave the lights it copied. Emitter radius 4.
#define Q1_BRIGHT_PER_LIGHT2    4.0426e-5f
#define Q1_EMITTER_RADIUS       4.0f

/*
=================
CL_CheckDynamicLightExclusion

[rerelease] `cl_dynamic_lights 2` - the default - means "on, except on the maps
named in cl_dynamic_lights_exclude". mguhub is the reason it exists: it is the
one map whose own lighting reads better without the dynamic_light set. Mode 1
is unconditional, for A/B-ing an excluded map without editing the list.

The list is whitespace- or comma-separated SHORT map names, the same form
cl.mapname is in - "mguhub", not "maps/mguhub.bsp".
=================
*/
#define DLIGHT_EXCLUDE_SEPARATORS   " \t\r\n,;"

static void CL_CheckDynamicLightExclusion(void)
{
    const char *p;
    size_t      maplen;

    cl_dynamiclights_excluded = false;

    if (!cl_dynamic_lights_exclude || !cl.mapname[0])
        return;

    maplen = strlen(cl.mapname);

    for (p = cl_dynamic_lights_exclude->string; *p; ) {
        size_t len;

        p += strspn(p, DLIGHT_EXCLUDE_SEPARATORS);
        if (!*p)
            break;

        len = strcspn(p, DLIGHT_EXCLUDE_SEPARATORS);
        if (len == maplen && !Q_strncasecmp(p, cl.mapname, len)) {
            cl_dynamiclights_excluded = true;
            return;
        }

        p += len;
    }
}

/*
=================================================================

  entity lump parsing

  Only the handful of keys that matter are kept. The lump is walked
  twice: once to find the aim entities that dynamic_lights target,
  and once to build the lights themselves.

=================================================================
*/

typedef struct {
    char    classname[32];
    char    targetname[64];
    char    target[64];
    vec3_t  origin;
    vec3_t  color;
    float   radius;
    float   intensity;
    float   cone_angle;
    float   vol_scale;
    float   angle;
    float   q3_light;       // Quake III "light" - and Quake 1's
    float   q3_radius;      // Quake III spotlight radius at its target
    int     style;
    int     q1_style;       // Quake 1 "style": 1-31 animate, 32+ the game switches
    int     spawnflags;
    int     d3light;        // a Doom 3 map's light ("_d3light", LIVE LIGHTS)
    bool    has_origin;
    bool    has_color;
    bool    has_cone;
    bool    has_angle;
    bool    q1_shadowlight; // Quake 1 "_shadowlight 1": KEX draws it as a real-time light
} entkeys_t;

// a light this file builds: a rerelease dynamic_light, or a Quake III light
/*
QUAKE 1's LIGHTS ARE MAP LIGHTS TOO (Matt, 2026-11-21, mg1: "a bunch of map
lights came over as light editor lights ... they should be those blacked or
dormant lights I can choose to override in the light editor like the quake 2
lights"). Two kinds:

  - KEX's real-time shadow lights: "dynamiclight" (no underscore - the Quake 1
    rerelease's own class, 7 on mg1/start, 19 on mg1/hub) or any light with
    "_shadowlight 1", keyed _shadowlightradius / _shadowlightintensity /
    _shadowlightconeangle / _shadowlightstyle - Quake II's dynamic_light keys
    with an underscore, read the same way. Before this nothing read them.
  - the lights Quake's light tool baked into lightmaps: light, light_fluoro,
    light_globe, light_torch_small_walltorch, mg1's light_candle... These used
    to be copied into the editor as placed lights on any map without a light
    file (LE_Q1EntityLights, light_q1_entities, now 0), which is what Matt saw.
    Now they are dormant here, brightness on the editor's own Quake 1 scale
    (q1_brightness), and "light replace" makes one a light of the file.

None of them emits unless cl_dynamic_lights is on, as for Quake II. A Quake 1
light the game switches does it through its style (32 and up), so switch_index
stays -1 and the style carries it, to a replacement too.
*/
static bool CL_IsQ1KexLight(const entkeys_t *ent)
{
    return !strcmp(ent->classname, "dynamiclight") || ent->q1_shadowlight;
}

static bool CL_IsDynamicLightEntity(const entkeys_t *ent)
{
    if (!strcmp(ent->classname, "dynamic_light"))
        return true;
    if (cl.bsp && cl.bsp->q1)
        return CL_IsQ1KexLight(ent) ||
            (!Q_strncasecmp(ent->classname, "light", 5) && (!ent->classname[5] || ent->classname[5] == '_'));
    // Quake III's, and a Doom 3 map's fill lights (bsp_d3.c build_entity_string
    // writes them in these keys)
    return cl.bsp && (cl.bsp->q3 || cl.bsp->d3) && !strcmp(ent->classname, "light");
}

typedef struct {
    char    name[64];
    vec3_t  origin;
} namedent_t;

// advances (data) past one { ... } block, filling (out). returns false at the
// end of the lump or on anything malformed.
static bool CL_ParseEntityBlock(const char **data, entkeys_t *out)
{
    char key[64];
    const char *token;

    memset(out, 0, sizeof(*out));
    out->intensity = 1.0f;
    out->q3_light = 300.0f;     // q3map's default
    out->q3_radius = 64.0f;
    // 0 is a real volumetric scale ("lights the room, makes no fog"), so the
    // memset above cannot stand in for "the map did not say"
    out->vol_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;
    VectorSet(out->color, 1.0f, 1.0f, 1.0f);

    token = COM_Parse(data);
    if (!*data && !*token)
        return false;
    if (strcmp(token, "{"))
        return false;

    while (1) {
        token = COM_Parse(data);
        if (!*data && !*token)
            return false;       // unterminated block
        if (!strcmp(token, "}"))
            break;

        // Quake 1's KEX keys are Quake II's with an underscore in front
        if (!strncmp(token, "_shadowlight", 12))
            token++;
        Q_strlcpy(key, token, sizeof(key));

        token = COM_Parse(data);
        if (!*data && !*token)
            return false;

        if (!strcmp(key, "shadowlight"))
            out->q1_shadowlight = atoi(token) != 0;
        else if (!strcmp(key, "style"))
            out->q1_style = atoi(token);
        else if (!strcmp(key, "color") && cl.bsp && cl.bsp->q1) {
            if (sscanf(token, "%f %f %f", &out->color[0], &out->color[1], &out->color[2]) == 3)
                out->has_color = true;
        } else if (!strcmp(key, "classname"))
            Q_strlcpy(out->classname, token, sizeof(out->classname));
        else if (!strcmp(key, "targetname"))
            Q_strlcpy(out->targetname, token, sizeof(out->targetname));
        else if (!strcmp(key, "target"))
            Q_strlcpy(out->target, token, sizeof(out->target));
        else if (!strcmp(key, "origin")) {
            if (sscanf(token, "%f %f %f", &out->origin[0], &out->origin[1], &out->origin[2]) == 3)
                out->has_origin = true;
        } else if (!strcmp(key, "_color")) {
            if (sscanf(token, "%f %f %f", &out->color[0], &out->color[1], &out->color[2]) == 3)
                out->has_color = true;
        } else if (!strcmp(key, "shadowlightradius"))
            out->radius = atof(token);
        else if (!strcmp(key, "shadowlightintensity"))
            out->intensity = atof(token);
        else if (!strcmp(key, "shadowlightconeangle")) {
            out->cone_angle = atof(token);
            out->has_cone = true;
        } else if (!strcmp(key, "shadowlightstyle"))
            out->style = atoi(token);
        else if (!strcmp(key, "volumetric_scale"))
            out->vol_scale = atof(token);
        else if (!strcmp(key, "spawnflags"))
            out->spawnflags = atoi(token);
        else if (!strcmp(key, "_d3light"))
            out->d3light = atoi(token);
        else if (!strcmp(key, "angle")) {
            out->angle = atof(token);
            out->has_angle = true;
        } else if (!strcmp(key, "light") || !strcmp(key, "_light"))
            out->q3_light = atof(token);
        else if (!strcmp(key, "radius"))
            out->q3_radius = atof(token);
    }

    return true;
}

/*
=================
CL_Q3LightKeys

A Quake III light as the dynamic_light keys the rest of this file reads. Its
reach is where q3map's 7500 * light / d^2 falls to 32 (of 255): light 300, the
default, reaches 265 units, much as a rerelease light of radius 265 does. A
starting point - the light editor is where it gets its real brightness.
=================
*/
static void CL_Q3LightKeys(entkeys_t *ent, const namedent_t *named, int num_named)
{
    float light = fabsf(ent->q3_light);

    ent->radius = sqrtf(7500.0f * light / 32.0f);
    ent->intensity = 1.0f;

    // a spotlight's cone: "radius" across at the distance of its target
    if (ent->target[0]) {
        for (int i = 0; i < num_named; i++) {
            vec3_t d;
            float dist;

            if (strcmp(named[i].name, ent->target))
                continue;
            VectorSubtract(named[i].origin, ent->origin, d);
            dist = VectorLength(d);
            if (dist > 0.0f) {
                ent->cone_angle = RAD2DEG(2.0f * atanf(max(ent->q3_radius, 1.0f) / dist));
                ent->has_cone = true;
            }
            break;
        }
    }
}

/*
=================
CL_LoadDynamicLights

Called once per map, after the BSP is loaded.
=================
*/
void CL_LoadDynamicLights(void)
{
    const char  *data;
    entkeys_t   ent;
    namedent_t  *named = NULL;
    int         num_named = 0, max_named = 0;
    int         num_lights = 0, skipped_off = 0, unresolved = 0;
    int         num_switchable = 0;

    CL_FreeDynamicLights();

    // the Quake III skull lamps' spot lights come out of the map too
    CL_LoadQ3Lamps();

    // cl.mapname is set by now, so settle the cl_dynamic_lights 2 exclusion
    // for this map once here rather than per frame
    CL_CheckDynamicLightExclusion();
    if (cl_dynamic_lights_exclude)
        cl_dynamic_lights_exclude->modified = false;

    if (!cl.bsp || !cl.bsp->entitystring)
        return;

    // pass 1: count, so both arrays can be sized exactly
    data = cl.bsp->entitystring;
    while (CL_ParseEntityBlock(&data, &ent)) {
        if (ent.targetname[0] && ent.has_origin)
            max_named++;
        if (CL_IsDynamicLightEntity(&ent))
            num_lights++;
    }

    if (!num_lights)
        return;

    cl_dynamiclights = Z_Mallocz(sizeof(cdynamiclight_t) * num_lights);
    if (max_named)
        named = Z_Mallocz(sizeof(namedent_t) * max_named);

    // pass 2a: collect the aim entities
    data = cl.bsp->entitystring;
    while (CL_ParseEntityBlock(&data, &ent)) {
        if (ent.targetname[0] && ent.has_origin && num_named < max_named) {
            Q_strlcpy(named[num_named].name, ent.targetname, sizeof(named[num_named].name));
            VectorCopy(ent.origin, named[num_named].origin);
            num_named++;
        }
    }

    // pass 2b: build the lights
    data = cl.bsp->entitystring;
    while (CL_ParseEntityBlock(&data, &ent)) {
        cdynamiclight_t *dl;
        int             switch_index;

        if (!CL_IsDynamicLightEntity(&ent) || !ent.has_origin)
            continue;

        float q1_brightness = 0.0f, q1_light = 0.0f, q1_peak = 1.0f;

        if (cl.bsp->q1 && strcmp(ent.classname, "dynamic_light")) {
            // Quake 1 (CL_IsQ1KexLight): no CS_DYNAMICLIGHTS - a light the
            // game switches is switched through its style
            ent.targetname[0] = 0;
            if (!CL_IsQ1KexLight(&ent)) {
                // a baked light: tools/q1matdev.py's brightness_rgb, as
                // LE_Q1EntityLights had it - the colour at its peak, the peak
                // in the brightness, 0..255 or 0..1 alike; a negative light
                // (Quake's darkness) is no light here
                vec3_t c;
                VectorCopy(ent.color, c);
                if (c[0] > 1.5f || c[1] > 1.5f || c[2] > 1.5f)
                    VectorScale(c, 1.0f / 255.0f, c);
                q1_peak = max(c[0], max(c[1], c[2]));
                if (q1_peak <= 0.0f) {
                    VectorSet(c, 1.0f, 1.0f, 1.0f);
                    q1_peak = 1.0f;
                }
                VectorScale(c, 1.0f / q1_peak, ent.color);
                q1_light = ent.q3_light;
                q1_brightness = q1_light * q1_light * Q1_BRIGHT_PER_LIGHT2 * q1_peak;
                ent.radius = 1.0f;          // reach is in the brightness
                ent.intensity = q1_light > 0.0f ? 1.0f : 0.0f;
                ent.style = (ent.q1_style > 0 && ent.q1_style < MAX_LIGHTSTYLES) ? ent.q1_style : 0;
                ent.target[0] = 0;          // a point light, as its old import was
                ent.has_cone = false;
            } else if (!ent.style && ent.q1_style > 0 && ent.q1_style < MAX_LIGHTSTYLES) {
                ent.style = ent.q1_style;
            }
        } else if (strcmp(ent.classname, "dynamic_light")) {
            // Quake III: always on, never switched; its keys made into these
            CL_Q3LightKeys(&ent, named, num_named);
            ent.targetname[0] = 0;
        }

        // A light with a targetname is switched by a trigger, and spawnflag 1
        // means it starts off. The game owns that state and publishes it as
        // CS_DYNAMICLIGHTS; all this side has to do is agree on the bit index,
        // which is position among targetnamed dynamic_lights in lump order.
        // Counted BEFORE the reach test below so the two sides cannot drift.
        switch_index = -1;
        if (ent.targetname[0]) {
            if (num_switchable < MAX_SWITCHABLE_DLIGHTS)
                switch_index = num_switchable;
            num_switchable++;
            if (ent.spawnflags & 1)
                skipped_off++;
        }

        // a light with no reach contributes nothing
        if (ent.radius <= 0.0f || ent.intensity <= 0.0f)
            continue;

        dl = &cl_dynamiclights[cl_num_dynamiclights];
        VectorCopy(ent.origin, dl->origin);
        VectorCopy(ent.color, dl->color);
        dl->style = ent.style;
        dl->d3light = ent.d3light;
        dl->switch_index = switch_index;
        dl->vol_scale = ent.vol_scale;
        dl->q1_brightness = q1_brightness;
        dl->q1_light = q1_light;
        // the size the old import gave a Quake 1 light, so replacing one is
        // the light it was
        dl->emitter_radius = q1_brightness > 0.0f ? Q1_EMITTER_RADIUS : 0.0f;

        // the maps are consistent about writing _color in 0..1, but a stray
        // 0..255 value would be blindingly wrong rather than subtly wrong
        if (dl->color[0] > 1.5f || dl->color[1] > 1.5f || dl->color[2] > 1.5f)
            VectorScale(dl->color, 1.0f / 255.0f, dl->color);

        // A KEX shadow light falls off to nothing at shadowlightradius, while
        // these lights are physical and fall off with the inverse square. The
        // radius is therefore what sets how bright the emitter has to be, and
        // the product is scaled by a cvar because there is no exact conversion.
        dl->intensity = ent.intensity * ent.radius;

        // direction comes from the aim entity when there is one
        if (ent.target[0]) {
            for (int i = 0; i < num_named; i++) {
                if (strcmp(named[i].name, ent.target))
                    continue;

                VectorSubtract(named[i].origin, dl->origin, dl->direction);
                if (VectorNormalize(dl->direction) > 0.0f)
                    dl->is_spot = true;
                break;
            }
            if (!dl->is_spot)
                unresolved++;
        }

        // ...and otherwise from "angle", using Quake's two magic values
        if (!dl->is_spot && ent.has_cone && ent.has_angle) {
            if (ent.angle == -1.0f)
                VectorSet(dl->direction, 0.0f, 0.0f, 1.0f);
            else if (ent.angle == -2.0f)
                VectorSet(dl->direction, 0.0f, 0.0f, -1.0f);
            else
                VectorSet(dl->direction, cosf(DEG2RAD(ent.angle)), sinf(DEG2RAD(ent.angle)), 0.0f);
            dl->is_spot = true;
        }

        // 321 of the 765 targeted lights set no cone angle of their own, but
        // their aim entity is still placed deliberately, so they are spots
        // with an engine default rather than point lights.
        dl->cone_angle = ent.has_cone ? ent.cone_angle : 0.0f;

        // where it stood as the map started (CL_RideDynamicLights)
        VectorCopy(dl->origin, dl->spawn_origin);
        VectorCopy(dl->direction, dl->spawn_direction);

        cl_num_dynamiclights++;
    }

    Z_Free(named);

    Com_DPrintf("%s: %d dynamic_light (%d switchable, %d off at spawn, %d unresolved targets)\n",
                cl.mapname, cl_num_dynamiclights, num_switchable, skipped_off, unresolved);
}

void CL_FreeDynamicLights(void)
{
    Z_Free(cl_dynamiclights);
    cl_dynamiclights = NULL;
    cl_num_dynamiclights = 0;

    CL_FreeQ3Lamps();
}

/*
=================
CL_AddDynamicLightsToScene

Called every frame from CL_AddEntities. The renderer culls these by
cluster once they are in the light list, so there is no visibility
work to do here.
=================
*/
void CL_AddDynamicLightsToScene(void)
{
    float scale;
    bool emit_unadopted;

    // the analytic light types only exist in the path tracers
    if (!CL_PathTraced())
        return;

    // the Quake III skull lamps' spot lights (q3lamps.c)
    CL_AddQ3LampsToScene();

    if (!cl_num_dynamiclights)
        return;

    // mode 2: on everywhere except the maps in cl_dynamic_lights_exclude.
    // Re-read the list when it changes so it can be edited without a map
    // reload, which is the whole point of having it as a cvar.
    if (cl_dynamic_lights_exclude->modified) {
        cl_dynamic_lights_exclude->modified = false;
        CL_CheckDynamicLightExclusion();
    }

    scale = max(0.0f, cl_dynamic_light_scale->value);

    // A dynamic_light no longer lights the map just by existing. It emits ONLY
    // when cl_dynamic_lights is explicitly turned on, which now exists to A/B
    // against the map's intended lighting rather than as the normal path - the
    // normal path is replacing the ones you want in the light editor, and a
    // replacement is drawn by lightedit.c instead of this.
    emit_unadopted = cl_dynamic_lights->integer && scale > 0.0f;
    if (cl_dynamic_lights->integer >= 2 && cl_dynamiclights_excluded)
        emit_unadopted = false;

    if (!emit_unadopted)
        return;

    CL_RideDynamicLights();
    for (int i = 0; i < cl_num_dynamiclights; i++) {
        const cdynamiclight_t *dl = &cl_dynamiclights[i];
        // a Quake 1 light is on the light editor's scale (cdynamiclight_t)
        float intensity = dl->q1_brightness > 0.0f
            ? dl->q1_brightness / 255.0f * Cvar_VariableValue("light_scale")
            : dl->intensity * scale;

        // a replaced entity is dead for good - the light editor draws a real
        // light in its place, and emitting here too would double it
        if (dl->replaced)
            continue;

        if (!CL_DynamicLightSwitchedOn(dl))
            continue;

        if (dl->style)
            intensity *= CL_LightStyleValue(dl->style);

        // a Doom 3 light: as the game has it now (LIVE LIGHTS)
        vec3_t color;
        VectorCopy(dl->color, color);
        if (dl->d3light) {
            vec3_t rgb;
            CL_D3_LiveLight(dl->d3light, rgb);
            const float peak = max(rgb[0], max(rgb[1], rgb[2]));
            intensity *= peak;
            if (peak > 0.0f)
                for (int k = 0; k < 3; k++)
                    color[k] *= rgb[k] / peak;
        }

        if (intensity <= 0.0f)
            continue;

        if (dl->is_spot) {
            float cone = dl->cone_angle > 0.0f ? dl->cone_angle : cl_dynamic_light_cone->value;
            float half = max(1.0f, cone * 0.5f);

            // V_AddSpotLight takes half angles from the axis; the inner one
            // gives the cone a soft edge instead of a hard circle
            V_AddSpotLight(dl->origin, dl->direction, intensity,
                           color[0], color[1], color[2],
                           half, half * 0.75f);
        } else {
            V_AddSphereLight(dl->origin, intensity,
                             color[0], color[1], color[2],
                             dl->emitter_radius > 0.0f ? dl->emitter_radius : DLIGHT_EMITTER_RADIUS);
        }

        // retunes the light just added; the sentinel puts it back on the
        // pt_fog_scale_dynamic class default, which is the normal case
        V_SetLightVolumetricScale(dl->vol_scale);

        // a map light, not a flash: the fog keeps it on the long history
        V_MarkLightFixture();
    }
}

/*
=================
CL_RideDynamicLights

A Doom 3 light bound to something - a lift's lamp, a skull's fire - where
the game has it now (doom3.c LIGHTS THAT RIDE): its marker, its pick and
what a replacement inherits follow it. Every other light stays where it
was made. Cheap enough to run more than once a frame.
=================
*/
void CL_RideDynamicLights(void)
{
    for (int i = 0; i < cl_num_dynamiclights; i++) {
        cdynamiclight_t *dl = &cl_dynamiclights[i];
        if (!dl->d3light)
            continue;
        CL_D3_LightRide(dl->d3light, dl->spawn_origin, dl->origin, 0);
        if (CL_D3_LightRide(dl->d3light, dl->spawn_direction, dl->direction, RIDE_DIR))
            VectorNormalize(dl->direction);
    }
}

/*
=================
CL_DynamicLightSwitchedOn

Whether the game currently has this light lit. The bits arrive in
CS_DYNAMICLIGHTS, published by SP_dynamic_light, and the index is position among
targetnamed dynamic_lights in lump order. A light with no targetname is
always on.
=================
*/
bool CL_DynamicLightSwitchedOn(const cdynamiclight_t *dl)
{
    unsigned switched;

    if (dl->switch_index < 0)
        return true;

    switched = strtoul(cl.configstrings[CS_DYNAMICLIGHTS], NULL, 16);

    return (switched & (1u << dl->switch_index)) != 0;
}

void CL_InitDynamicLights(void)
{
    // Whether UNADOPTED dynamic_light entities light the map. This now
    // defaults OFF: a dynamic_light is a candidate for the light editor, not
    // lighting in its own right, so the cvar exists to A/B against the map's
    // intended lighting rather than as the normal path.
    //
    //   0  off - candidates only (the default)
    //   1  on everywhere
    //   2  on except on the maps in cl_dynamic_lights_exclude
    //
    // Replacement lights ignore this entirely; lightedit.c draws those.
    // NOTE this is CVAR_ARCHIVE, so the default alone changes nothing for an
    // existing install - the seta line in each q2config.cfg wins and both were
    // edited to 0 alongside this.
    cl_dynamic_lights = Cvar_Get("cl_dynamic_lights", "0", CVAR_ARCHIVE);

    // Maps that look better WITHOUT the dynamic_light set, for mode 2. Short
    // map names, separated by spaces or commas.
    cl_dynamic_lights_exclude = Cvar_Get("cl_dynamic_lights_exclude", "mguhub", CVAR_ARCHIVE);

    // Converts shadowlightintensity * shadowlightradius into the engine's
    // light units. There is no exact conversion - a KEX shadow light is
    // clamped to its radius and these are inverse-square - so this is the
    // knob to turn if the maps come out too bright or too dark.
    cl_dynamic_light_scale = Cvar_Get("cl_dynamic_light_scale", "0.5", CVAR_ARCHIVE);

    // Full cone angle, in degrees, for a light that aims at something but
    // sets no shadowlightconeangle of its own.
    cl_dynamic_light_cone = Cvar_Get("cl_dynamic_light_cone", "45", CVAR_ARCHIVE);

    CL_InitQ3Lamps();
}
