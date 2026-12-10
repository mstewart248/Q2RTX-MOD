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

// Main windowed and fullscreen graphics interface module. This module
// is used for both the software and OpenGL rendering versions of the
// Quake refresh engine.


#include "client.h"
#include "refresh/images.h"
#include "refresh/models.h"

// Console variables that we need to access from this module
cvar_t      *vid_rtx;
#if REF_D3D12
// the D3D12 renderer did not start this session: the menu stops offering it
static bool d3d12_start_failed;
#endif
cvar_t      *vid_geometry;
cvar_t      *vid_modelist;
cvar_t      *vid_fullscreen;
cvar_t      *_vid_fullscreen;
cvar_t      *vid_display;
cvar_t      *vid_displaylist;

// used in gl and vkpt renderers
int registration_sequence;

#define MODE_GEOMETRY   1
#define MODE_FULLSCREEN 2
#define MODE_MODELIST   4

static int  mode_changed;

/*
==========================================================================

HELPER FUNCTIONS

==========================================================================
*/

// 640x480 800x600 1024x768
// 640x480@75
// 640x480@75:32
// 640x480:32@75
bool VID_GetFullscreen(vrect_t *rc, int *freq_p, int *depth_p)
{
    unsigned long w, h, freq, depth;
    char *s;
    int mode;

    // fill in default parameters
    rc->x = 0;
    rc->y = 0;
    rc->width = 640;
    rc->height = 480;

    if (freq_p)
        *freq_p = 0;
    if (depth_p)
        *depth_p = 0;

    if (!vid_modelist || !vid_fullscreen)
        return false;

    s = vid_modelist->string;
    while (Q_isspace(*s))
        s++;
    if (!*s)
        return false;

    mode = 1;
    while (1) {
        if (!strncmp(s, "desktop", 7)) {
            s += 7;
            if (*s && !Q_isspace(*s)) {
                Com_DPrintf("Mode %d is malformed\n", mode);
                return false;
            }
            w = h = freq = depth = 0;
        } else {
            w = strtoul(s, &s, 10);
            if (*s != 'x' && *s != 'X') {
                Com_DPrintf("Mode %d is malformed\n", mode);
                return false;
            }
            h = strtoul(s + 1, &s, 10);
            freq = depth = 0;
            if (*s == '@') {
                freq = strtoul(s + 1, &s, 10);
                if (*s == ':') {
                    depth = strtoul(s + 1, &s, 10);
                }
            } else if (*s == ':') {
                depth = strtoul(s + 1, &s, 10);
                if (*s == '@') {
                    freq = strtoul(s + 1, &s, 10);
                }
            }
        }
        if (mode == vid_fullscreen->integer) {
            break;
        }
        while (Q_isspace(*s))
            s++;
        if (!*s) {
            Com_DPrintf("Mode %d not found\n", vid_fullscreen->integer);
            return false;
        }
        mode++;
    }

    // sanity check
    if (w < 64 || w > 8192 || h < 64 || h > 8192 || freq > 1000 || depth > 32) {
        Com_DPrintf("Mode %lux%lu@%lu:%lu doesn't look sane\n", w, h, freq, depth);
        return false;
    }

    rc->width = w;
    rc->height = h;

    if (freq_p)
        *freq_p = freq;
    if (depth_p)
        *depth_p = depth;

    return true;
}

// 640x480
// 640x480+0
// 640x480+0+0
// 640x480-100-100
bool VID_GetGeometry(vrect_t *rc)
{
    unsigned long w, h;
    long x, y;
    char *s;

    // fill in default parameters
    rc->x = 100;
    rc->y = 100;
    rc->width = 1280;
    rc->height = 720;

    if (!vid_geometry)
        return false;

    s = vid_geometry->string;
    if (!*s)
        return false;

    w = strtoul(s, &s, 10);
    if (*s != 'x' && *s != 'X') {
        Com_DPrintf("Geometry string is malformed\n");
        return false;
    }
    h = strtoul(s + 1, &s, 10);
	x = rc->x;
	y = rc->y;
    if (*s == '+' || *s == '-') {
        x = strtol(s, &s, 10);
        if (*s == '+' || *s == '-') {
            y = strtol(s, &s, 10);
        }
    }

    // sanity check
    if (w < 64 || w > 8192 || h < 64 || h > 8192) {
        Com_DPrintf("Geometry %lux%lu doesn't look sane\n", w, h);
        return false;
    }

    rc->x = x;
    rc->y = y;
    rc->width = w;
    rc->height = h;

    return true;
}

void VID_SetGeometry(vrect_t *rc)
{
    char buffer[MAX_QPATH];

    if (!vid_geometry)
        return;

    Q_snprintf(buffer, sizeof(buffer), "%dx%d%+d%+d",
               rc->width, rc->height, rc->x, rc->y);
    Cvar_SetByVar(vid_geometry, buffer, FROM_CODE);
}

void VID_ToggleFullscreen(void)
{
    if (!vid_fullscreen || !_vid_fullscreen)
        return;

    if (!vid_fullscreen->integer) {
        if (!_vid_fullscreen->integer) {
            Cvar_Set("_vid_fullscreen", "1");
        }
        Cbuf_AddText(&cmd_buffer, "set vid_fullscreen $_vid_fullscreen\n");
    } else {
        Cbuf_AddText(&cmd_buffer, "set vid_fullscreen 0\n");
    }
}

/*
==========================================================================

LOADING / SHUTDOWN

==========================================================================
*/

/*
============
CL_RunResfresh
============
*/
void CL_RunRefresh(void)
{
    if (!cls.ref_initialized) {
        return;
    }

    VID_PumpEvents();

    if (mode_changed) {
        if (mode_changed & MODE_FULLSCREEN) {
            VID_SetMode();
            if (vid_fullscreen->integer) {
                Cvar_Set("_vid_fullscreen", vid_fullscreen->string);
            }
        } else {
            if (vid_fullscreen->integer) {
                if (mode_changed & MODE_MODELIST) {
                    VID_SetMode();
                }
            } else {
                if (mode_changed & MODE_GEOMETRY) {
                    VID_SetMode();
                }
            }
        }
        mode_changed = 0;
    }

    CL_ApplyPendingRestart();
}

/*
============
CL_ApplyPendingRestart

Service a renderer restart that a CVAR_REFRESH or CVAR_FILES cvar asked for.

WHY THIS IS SEPARATE FROM CL_RunRefresh.  The pending bit is set the instant the
cvar changes, but the restart only happens on the next pass through the frame
loop - and one caller changes those cvars with a demo already queued to start
before that pass ever runs.

"q2rtx +game rerelease" (rerelease.bat) is that caller.  fs_game_changed
(src/common/files.c) restarts the filesystem - which restarts the renderer once,
correctly - and then re-execs default.cfg, q2rtx.cfg, q2config.cfg and
autoexec.cfg from the NEW game directory.  Each gamedir keeps its OWN
q2config.cfg, so any CVAR_FILES or CVAR_REFRESH cvar whose two copies have
drifted apart is a real change at that moment: today that is
pt_model_smooth_angle, 60 in baseq2/q2config.cfg and 120 in
rerelease/q2config.cfg.  That marks a restart pending, and the very next thing
Qcommon_Init does is run client_start - the attract loop - so the Vulkan device
was torn down and rebuilt in the middle of the first demo, right after its first
map finished loading.  Two launches in a row died at the same spot.

So Qcommon_Init calls this in between, while nothing is loaded and a restart
costs nothing.  By the time the demo starts there is nothing left pending.

(Since 11-12 "+game <dir>" is set with the +set commands, before the filesystem
starts - Com_AddEarlyCommands - so rerelease.bat never starts in baseq2 and
this no longer fires for it.  A gamedir changed late still can.)
============
*/
void CL_ApplyPendingRestart(void)
{
    if (!cls.ref_initialized) {
        return;
    }

    if (!(cvar_modified & (CVAR_REFRESH | CVAR_FILES))) {
        return;
    }

    /* NAME THE CULPRIT.  Scanning for cvars with `modified` set cannot do this:
       Cvar_Get marks every cvar it CREATES as modified, so the first restart of
       a session reported all seven CVAR_REFRESH cvars - ray_tracing_api, sli,
       vid_display, vid_hwgamma, vid_rtx, vk_gpu_diag, vk_validation - and named
       the one that actually changed only by accident.  cvar.c records the cvar
       whose change set the bit, which is the only place that knows it. */
    Com_Printf("vid_restart: triggered by %s\n",
               cvar_modified_by[0] ? cvar_modified_by : "an unnamed cvar");
    cvar_modified_by[0] = 0;

    if (cvar_modified & CVAR_REFRESH) {
        CL_RestartRefresh(true);
        /* A full refresh restart already re-registers files, so clearing only CVAR_REFRESH
           left CVAR_FILES pending and cost a SECOND complete renderer restart on the very
           next frame. Every restart is a chance to hit a device-lifetime bug, so the
           cheapest fix for restart crashes is to stop doing redundant restarts. */
        cvar_modified &= ~(CVAR_REFRESH | CVAR_FILES);
    } else {
        CL_RestartRefresh(false);
        cvar_modified &= ~CVAR_FILES;
    }
}

static void vid_geometry_changed(cvar_t *self)
{
    mode_changed |= MODE_GEOMETRY;
}

static void vid_fullscreen_changed(cvar_t *self)
{
    mode_changed |= MODE_FULLSCREEN;
}

static void vid_modelist_changed(cvar_t *self)
{
    mode_changed |= MODE_MODELIST;
}

/*
============
CL_InitRefresh
============
*/
void CL_InitRefresh(void)
{
    char *modelist;

    if (cls.ref_initialized) {
        return;
    }

    vid_display = Cvar_Get("vid_display", "0", CVAR_ARCHIVE | CVAR_REFRESH);
    vid_displaylist = Cvar_Get("vid_displaylist", "\"<unknown>\" 0", CVAR_ROM);

    Com_SetLastError(NULL);

    modelist = VID_GetDefaultModeList();
    if (!modelist) {
        Com_Error(ERR_FATAL, "Couldn't initialize refresh: %s", Com_GetLastError());
    }

    // Create the video variables so we know how to start the graphics drivers

	vid_rtx = Cvar_Get("vid_rtx", 
#if REF_VKPT
		"1",
#else
		"0",
#endif
		CVAR_REFRESH | CVAR_ARCHIVE);

    vid_fullscreen = Cvar_Get("vid_fullscreen", "0", CVAR_ARCHIVE);
    _vid_fullscreen = Cvar_Get("_vid_fullscreen", "1", CVAR_ARCHIVE);
    vid_modelist = Cvar_Get("vid_modelist", modelist, 0);
    vid_geometry = Cvar_Get("vid_geometry", VID_GEOMETRY, CVAR_ARCHIVE);

    Z_Free(modelist);

    if (vid_fullscreen->integer) {
        Cvar_Set("_vid_fullscreen", vid_fullscreen->string);
    } else if (!_vid_fullscreen->integer) {
        Cvar_Set("_vid_fullscreen", "1");
    }

    Com_SetLastError(NULL);

#if REF_SOFT
    // the arcade machine's Quake II (client/arcade.c) draws in software, as
    // the original did, whatever the player's config says
    if (CL_ArcadeChild() && vid_rtx->integer != 2)
        Cvar_Set("vid_rtx", "2");
#endif

	// the renderer menu's Direct3D 12 choice (q2rtx.menu)
#if REF_D3D12
	Cvar_FullSet("vid_d3d12_available", d3d12_start_failed ? "0" : "1", CVAR_ROM, FROM_CODE);
#else
	Cvar_FullSet("vid_d3d12_available", "0", CVAR_ROM, FROM_CODE);
#endif

#if REF_D3D12
	// vid_rtx 3 is the D3D12 path tracer (src/refresh/d3d12, experimental)
	if (vid_rtx->integer == 3)
		R_RegisterFunctionsD3D12();
	else
#endif
#if REF_SOFT
	// vid_rtx 2 is the software renderer, whichever of the others are built
	if (vid_rtx->integer == 2)
		R_RegisterFunctionsSW();
	else
#endif
#if REF_GL && REF_VKPT
	if (vid_rtx->integer)
		R_RegisterFunctionsRTX();
	else
		R_RegisterFunctionsGL();
#elif REF_GL
	R_RegisterFunctionsGL();
#elif REF_VKPT
	R_RegisterFunctionsRTX();
#else
#error "REF_GL and REF_VKPT are both disabled, at least one has to be enableds"
#endif

    cls.ref_type = R_Init(true);
#if REF_D3D12 && REF_VKPT
    // vid_rtx is archived: a D3D12 renderer that cannot start on this machine
    // must not leave a game that dies at every launch. Back to Vulkan.
    if (cls.ref_type == REF_TYPE_NONE && vid_rtx->integer == 3) {
        Com_WPrintf("The D3D12 renderer did not start; using the Vulkan one (vid_rtx 1).\n");
        d3d12_start_failed = true;
        Cvar_FullSet("vid_d3d12_available", "0", CVAR_ROM, FROM_CODE);
        Cvar_Set("vid_rtx", "1");
        R_RegisterFunctionsRTX();
        cls.ref_type = R_Init(true);
    }
#endif
    if (cls.ref_type == REF_TYPE_NONE) {
        Com_Error(ERR_FATAL, "Couldn't initialize refresh: %s", Com_GetLastError());
    }

    cls.ref_initialized = true;

    vid_geometry->changed = vid_geometry_changed;
    vid_fullscreen->changed = vid_fullscreen_changed;
    vid_modelist->changed = vid_modelist_changed;

    mode_changed = 0;

    FX_Init();

    // Initialize the rest of graphics subsystems
    V_Init();
    SCR_Init();
    UI_Init();

    SCR_RegisterMedia();
    Con_RegisterMedia();

    cvar_modified &= ~(CVAR_FILES | CVAR_REFRESH);
}

/*
============
CL_ShutdownRefresh
============
*/
void CL_ShutdownRefresh(void)
{
    if (!cls.ref_initialized) {
        return;
    }

    // Shutdown the rest of graphics subsystems
    V_Shutdown();
    SCR_Shutdown();
    UI_Shutdown();

    vid_geometry->changed = NULL;
    vid_fullscreen->changed = NULL;
    vid_modelist->changed = NULL;

    R_Shutdown(true);

    cls.ref_initialized = false;
    cls.ref_type = REF_TYPE_NONE;

    // no longer active
    cls.active = ACT_MINIMIZED;

    Z_LeakTest(TAG_RENDERER);
}


refcfg_t r_config;

ref_type_t(*R_Init)(bool total) = NULL;
void(*R_Shutdown)(bool total) = NULL;
void(*R_BeginRegistration)(const char *map) = NULL;
void(*R_SetSky)(const char *name, float rotate, int autorotate, const vec3_t axis) = NULL;
void(*R_EndRegistration)(void) = NULL;
void(*R_RenderFrame)(refdef_t *fd, int waterLevel) = NULL;
void(*R_LightPoint)(const vec3_t origin, vec3_t light) = NULL;
void(*R_ClearColor)(void) = NULL;
void(*R_SetAlpha)(float clpha) = NULL;
void(*R_SetAlphaScale)(float alpha) = NULL;
void(*R_SetColor)(uint32_t color) = NULL;
void(*R_SetClipRect)(const clipRect_t *clip) = NULL;
void(*R_SetScale)(float scale) = NULL;
void(*R_DrawChar)(int x, int y, int flags, int ch, qhandle_t font) = NULL;
int(*R_DrawString)(int x, int y, int flags, size_t maxChars,
	const char *string, qhandle_t font) = NULL;
void(*R_DrawPic)(int x, int y, qhandle_t pic) = NULL;
void(*R_DrawStretchPic)(int x, int y, int w, int h, qhandle_t pic) = NULL;
void(*R_DrawRotatedPic)(float cx, float cy, float w, float h, float angle, qhandle_t pic) = NULL;
void(*R_DrawStretchSubPic)(float x, float y, float w, float h,
	float s1, float t1, float s2, float t2, qhandle_t pic) = NULL;
bool(*R_DrawModel2D)(float x, float y, float w, float h,
	float fov_x, float fov_y, const entity_t *ent) = NULL;
bool(*R_ModelBounds)(qhandle_t model, vec3_t mins, vec3_t maxs) = NULL;
void(*R_TileClear)(int x, int y, int w, int h, qhandle_t pic) = NULL;
void(*R_DrawFill8)(int x, int y, int w, int h, int c) = NULL;
void(*R_DrawFill32)(int x, int y, int w, int h, uint32_t color) = NULL;
void(*R_BeginFrame)(void) = NULL;
void(*R_EndFrame)(void) = NULL;
void(*R_ModeChanged)(int width, int height, int flags, int rowbytes, void *pixels) = NULL;
void(*R_AddDecal)(decal_t *d) = NULL;
bool(*R_InterceptKey)(unsigned key, bool down) = NULL;
bool(*R_IsHDR)(void) = NULL;
void(*R_LatencySleep)(void) = NULL;
bool(*R_SoundTrace)(const r_sound_trace_t *trace, const char **why) = NULL;
int(*R_FlowEmit)(const r_flow_emit_t *emit) = NULL;
void(*R_D3GuiUpdate)(int slot, const byte *rgba, int width, int height) = NULL;
void(*R_D3GuiCrt)(int slot, int mode) = NULL;
void(*R_D3Marquee)(int games) = NULL;
int(*R_D3Material)(const char *name) = NULL;
bool(*R_UpdateRawImage)(qhandle_t pic, const char *name, const byte *rgba, int width, int height) = NULL;

void(*IMG_Unload)(image_t *image) = NULL;
void(*IMG_Load)(image_t *image, byte *pic) = NULL;
byte* (*IMG_ReadPixels)(int *width, int *height, int *rowbytes) = NULL;
float* (*IMG_ReadPixelsHDR)(int *width, int *height) = NULL;
bool IMG_ReadPixelsTakesHDR = false;
void (*R_GrabView)(void) = NULL;
byte* (*IMG_ReadGrabbedView)(int *width, int *height, int *rowbytes) = NULL;

int(*MOD_LoadMD2)(model_t *model, const void *rawdata, size_t length, const char* mod_name) = NULL;
#if USE_MD3
int(*MOD_LoadMD3)(model_t *model, const void *rawdata, size_t length, const char* mod_name) = NULL;
#endif
int(*MOD_LoadIQM)(model_t* model, const void* rawdata, size_t length, const char* mod_name) = NULL;
int(*MOD_LoadMD5)(model_t* model, const void* rawdata, size_t length, const char* mod_name) = NULL;
int(*MOD_LoadD3Mesh)(model_t* model, const void* rawdata, size_t length, const char* mod_name) = NULL;
void(*MOD_Reference)(model_t *model) = NULL;
mod_trace_mesh_t MOD_TraceMesh = NULL;
mod_blood_skin_splat_t MOD_BloodSkinSplat = NULL;

float R_ClampScale(cvar_t *var)
{
	if (!var)
		return 1.0f;

	if (var->value)
		return 1.0f / Cvar_ClampValue(var, 1.0f, 10.0f);

	if (r_config.width >= 3840 && r_config.height >= 2160)
		return 0.25f; // 4x scaling

	if (r_config.width >= 1920 && r_config.height >= 1080)
		return 0.5f;  // 2x scaling

	return 1.0f;
}
