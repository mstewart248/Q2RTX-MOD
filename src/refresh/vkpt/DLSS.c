// Copyright (c) 2023 Matt Stewart (Stolen and Bastardized) from Sultim Tsyrendashiev
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#include "DLSS.h"
#include "DLSSG.h"
#include "DLSSNR.h"
#include "reflex.h"
#include <float.h>
#include <math.h>

#ifndef _WIN32
#include <dirent.h>
#include <unistd.h>
#endif

DLSS dlssObj;
extern cvar_t* cvar_pt_dlss;    // defined by main.c's UBO cvar list
cvar_t* cvar_pt_dlss_dldn = NULL;

/* Whether nvngx_dlssd.dll / nvngx_dlssg.dll are there and this GPU can run them.
   See DLSSPublishAvailability. */
static qboolean dlssRRAvailable = qfalse;
static qboolean dlssFGAvailable = qfalse;
cvar_t* cvar_pt_dlss_split_fields = NULL;
cvar_t* cvar_pt_dlss_bypass_denoiser = NULL;
cvar_t* cvar_pt_dlss_field_res = NULL;
cvar_t* cvar_pt_dlss_diff_hitdist = NULL;
cvar_t* cvar_pt_dlss_reflected_albedo = NULL;
cvar_t* cvar_pt_dlss_spec_motion = NULL;
cvar_t* cvar_pt_dlss_rr_mat_yflip = NULL;
static cvar_t* cvar_pt_dlss_vram_retry = NULL;
static cvar_t* cvar_pt_dlss_model = NULL;       // see DLSSModelPreset
static cvar_t* cvar_pt_dlss_rr_model = NULL;
static void DlssModelChanged(cvar_t* self);
/* What the last Vulkan feature create returned (ValidateDLSSFeature): DLSSApply
   reads it to tell a feature NGX had no video memory for (#53) from other failures. */
static NVSDK_NGX_Result dlssLastCreateResult = NVSDK_NGX_Result_Success;
// UBO cvars, defined in main.c by the UBO_CVAR_LIST expansion.
extern cvar_t* cvar_pt_dlss_bt_guide;
extern cvar_t* cvar_pt_dlss_animated_responsive;
extern cvar_t* cvar_pt_projection;
qboolean recreateSwapChain = qfalse;
qboolean dlssModeChanged = qfalse;
extern cvar_t* scr_viewsize;
extern cvar_t* vid_rtx;
int oldCvarValue;

/* Ray Reconstruction taking over from TAA and the denoiser - see the long note above
   DlssRayReconstructionSelected. Up here because InitDLSSCvars seeds them.
   dldn_prev is pt_dlss_dldn as the player last left it, the "before" of the edge
   test (pt_dlss's is oldCvarValue). The two held cvars are what turning RR on
   switched off, given back when it goes off; -1 holds nothing. */
static int dldn_prev = 0;
static cvar_t* cvar_pt_dlss_dldn_prev_taa = NULL;
static cvar_t* cvar_pt_dlss_dldn_prev_denoiser = NULL;
extern cvar_t* cvar_flt_enable;     // main.c's UBO cvar list
static qboolean RRSelectedBy(int dlss, int dldn);
static void DlssRayReconstructionSelected(qboolean was, qboolean now);
static void DlssRayReconstructionUpgrade(void);

void InitDLSSCvars() 
{
    cvar_pt_dlss = Cvar_Get("pt_dlss", "0", CVAR_ARCHIVE);
    cvar_pt_dlss_dldn = Cvar_Get("pt_dlss_dldn", "0", CVAR_ARCHIVE);

    // Full-resolution reflection/refraction fields instead of checkerboarding them.
    //   0 - off, classic Q2RTX checkerboard
    //   1 - on whenever DLSS is enabled (Super Resolution or Ray Reconstruction)
    //   2 - always on, even without DLSS
    // Checkerboard rendering is explicitly listed as a practice to avoid in the
    // DLSS-RR integration guide (3.5), and it also feeds DLSS-SR inconsistent motion
    // vectors on glass and water. Costs a second lighting pass over the frame.
    cvar_pt_dlss_split_fields = Cvar_Get("pt_dlss_split_fields", "1", CVAR_ARCHIVE);

    // Whether DLSS Ray Reconstruction replaces A-SVGF entirely (1) or runs on top of it
    // (0). 1 is what the RR integration guide asks for - RR wants the raw noisy signal
    // and assumes independent samples, which A-SVGF's temporal accumulation violates.
    // 0 restores the pre-existing behaviour of stacking both denoisers, which is less
    // correct but much smoother if RR alone is not converging.
    cvar_pt_dlss_bypass_denoiser = Cvar_Get("pt_dlss_bypass_denoiser", "1", CVAR_ARCHIVE);

    // Hand DLSS-RR the diffuse hit distance guide. IMG_PT_RAYLENGTH_DIFFUSE had no live
    // writer at all until 2026-08-21 and the eval param was commented out, so RR was
    // sizing its diffuse spatial filter with no signal. 0 restores that for an A/B.
    // Registered here rather than lazily at eval time so it exists from startup and
    // shows up in cvarlist.
    cvar_pt_dlss_diff_hitdist = Cvar_Get("pt_dlss_diff_hitdist", "1", CVAR_ARCHIVE);

    // Reflected albedo guide - the base colour of the surface seen IN the reflection, so
    // RR can demodulate before filtering instead of blurring the reflected texture.
    // IMG_PT_REFLECTED_ALBEDO was written and cleared all along but never handed over.
    // Default 0: not judged by eye yet.
    cvar_pt_dlss_reflected_albedo = Cvar_Get("pt_dlss_reflected_albedo", "0", CVAR_ARCHIVE);

    // HOW DLSS-RR LEARNS WHERE REFLECTIONS MOVE (RR integration guide 3.4.8 / 3.4.9).
    // The guide offers two inputs for it: specular motion vectors, or the specular hit
    // distance plus the camera's world-to-view and view-to-clip matrices, from which RR
    // works out the motion of the reflected image itself. Streamline integrations always
    // send the matrices. Ours sent only the vectors, and on every pixel that is not a
    // glass/water split those are the SURFACE's motion - telling RR that a reflection on a
    // glossy floor slides along with the floor.
    //   0 - specular motion vectors only (the old behaviour, default until judged by eye)
    //   1 - hit distance + matrices, no specular motion vectors: RR derives reflection
    //       motion for every pixel. Glass and water lose their exact mirrored vectors.
    //   2 - both
    //   3 - neither: no reflection motion at all, RR moves a reflection with the surface
    //       it is on (the primary motion vectors). 11-25, Matt: "I want to see if it looks
    //       better with the reflection motion vectors off".
    // Not archived: a console A/B knob (its menu row was removed 11-25: 0 with
    // pt_dlss_guide_albedo_share 2 is what Matt settled on). 1 and 2
    // are ignored for the non-rectilinear projections, which have no projection matrix.
    cvar_pt_dlss_spec_motion = Cvar_Get("pt_dlss_spec_motion", "0", 0);

    // The view-to-clip matrix handed over with pt_dlss_spec_motion 1/2 is this tree's
    // Vulkan projection, whose y points DOWN; the SDK is written against D3D's y-up clip
    // space and does not say which it expects. 1 negates the y row. If reflections
    // move the wrong way vertically under pt_dlss_spec_motion 1, flip this.
    cvar_pt_dlss_rr_mat_yflip = Cvar_Get("pt_dlss_rr_mat_yflip", "0", 0);

    // Resolution of the reflection/refraction layers while split fields are active.
    //   1 - both layers at full internal render resolution
    //   2 - both layers at half resolution: they are traced on alternating rows and the
    //       combine pass fills the untraced rows from their neighbour. Same ray count as
    //       the classic checkerboard, but coherent rather than interleaved. Only
    //       reflect/refract materials are affected - opaque geometry stays full res.
    // No effect when pt_dlss_split_fields resolves to off. Safe to change live - the field
    // layout and every image size stay the same, so no renderer reinitialization.
    cvar_pt_dlss_field_res = Cvar_Get("pt_dlss_field_res", "1", CVAR_ARCHIVE);

    // GitHub #53: when the feature could not be made for want of video memory, make the
    // screen images smaller (their photo-mode / DRS headroom, vkpt_vram_drop_headroom)
    // and try again, instead of switching DLSS off. 0 = switch it off as before (A/B).
    cvar_pt_dlss_vram_retry = Cvar_Get("pt_dlss_vram_retry", "1", 0);

    // Which DLSS model runs, by NGX preset number (DLSSModelPreset has the table).
    // 0 = the newest one. pt_dlss_model is Super Resolution's: 5 E, 6 F, 10 J, 11 K, 12 L,
    // 13 M, -1 NVIDIA's choice for the quality mode. pt_dlss_rr_model is Ray
    // Reconstruction's: 4 D, 5 E, 6 F. Live.
    cvar_pt_dlss_model = Cvar_Get("pt_dlss_model", "0", CVAR_ARCHIVE);
    cvar_pt_dlss_rr_model = Cvar_Get("pt_dlss_rr_model", "0", CVAR_ARCHIVE);
    cvar_pt_dlss_model->changed = DlssModelChanged;
    cvar_pt_dlss_rr_model->changed = DlssModelChanged;

    oldCvarValue = cvar_pt_dlss->integer;
    cvar_pt_dlss->changed = viewsize_changed;
    cvar_pt_dlss_dldn->changed = DlssModeChanged;
    // Seed the RR edge test with what the config left, so loading a config with RR
    // already on does not read as the player turning it on.
    dldn_prev = cvar_pt_dlss_dldn->integer;
    cvar_pt_dlss_dldn_prev_taa = Cvar_Get("pt_dlss_dldn_prev_taa", "-1", CVAR_ARCHIVE);
    cvar_pt_dlss_dldn_prev_denoiser = Cvar_Get("pt_dlss_dldn_prev_denoiser", "-1", CVAR_ARCHIVE);
    cvar_pt_dlss_split_fields->changed = DlssSplitFieldsChanged;
    cvar_pt_dlss_field_res->changed = DlssFieldResChanged;
    // The mode the config left, without viewsize_changed's vid_rtx 0/1: the renderer is
    // starting anyway. On Vulkan that toggle set 1 over 1 and CL_InitRefresh / the
    // restart cleared its CVAR_REFRESH bit, so nothing changes there; but the D3D12
    // renderer runs this too (vkpt_init_frontend), and it turned vid_rtx 3 into an
    // archived 1 - the next vid_restart, or launch, came up in Vulkan.
    DLSSModeSelected(cvar_pt_dlss);
}

// True when the path tracer should trace two full-resolution layers (field 0 =
// reflection, field 1 = refraction) rather than two checkerboard halves.
// Multi-GPU is excluded: there the two fields are how work is split across devices.
qboolean DLSSSplitFieldsEnabled() {
    if (cvar_pt_dlss_split_fields == NULL)
        return qfalse;

    if (qvk.device_count > 1)
        return qfalse;

    switch (cvar_pt_dlss_split_fields->integer) {
        case 1:  return DLSSEnabled();
        case 2:  return qtrue;
        default: return qfalse;
    }
}

// True when the reflection and refraction layers are traced at half vertical
// resolution - alternating rows, filled in from the neighbouring row by the combine
// pass. Applies only to reflect/refract materials; opaque geometry is always full
// resolution.
qboolean DLSSFieldHalfRes() {
    if (!DLSSSplitFieldsEnabled())
        return qfalse;

    return (cvar_pt_dlss_field_res != NULL && cvar_pt_dlss_field_res->integer == 2)
        ? qtrue : qfalse;
}

// Report what the cvar actually resolved to. It silently does nothing while
// pt_dlss_split_fields resolves to off, which is easy to mistake for the mode being
// broken.
void DlssFieldResChanged(cvar_t* self) {
    if (!DLSSSplitFieldsEnabled()) {
        Com_Printf("pt_dlss_field_res %d: no effect - split fields are off "
            "(pt_dlss_split_fields %d, pt_dlss %d)\n", self->integer,
            cvar_pt_dlss_split_fields ? cvar_pt_dlss_split_fields->integer : 0,
            cvar_pt_dlss ? cvar_pt_dlss->integer : 0);
        return;
    }

    Com_Printf("pt_dlss_field_res %d: reflection/refraction at %s render resolution\n",
        self->integer, (self->integer == 2) ? "half" : "full");
}

// True when DLSS Ray Reconstruction is the active denoiser, i.e. A-SVGF must be
// bypassed and the RR guide buffers are what matters.
qboolean DLSSRayReconstructionActive() {
    return (DLSSEnabled() && DLSSModeDenoise() == 1) ? qtrue : qfalse;
}

// True when RR should be the *only* denoiser, i.e. A-SVGF must be skipped.
qboolean DLSSBypassDenoiser() {
    if (!DLSSRayReconstructionActive())
        return qfalse;
    // flt_enable 1 under RR: the player turned the denoiser back on after RR switched
    // it off (DlssRayReconstructionSelected), so A-SVGF runs under RR - the path
    // pt_dlss_bypass_denoiser 0 takes
    if (cvar_flt_enable && cvar_flt_enable->integer != 0)
        return qfalse;
    return (cvar_pt_dlss_bypass_denoiser != NULL && cvar_pt_dlss_bypass_denoiser->integer != 0)
        ? qtrue : qfalse;
}

void DlssSplitFieldsChanged(cvar_t* self) {
    // Changing the field layout changes the size of every path-tracer screen image,
    // so the renderer has to be reinitialized.
    recreateSwapChain = qtrue;
    Cvar_SetByVar(vid_rtx, "0", FROM_MENU);
    Cvar_SetByVar(vid_rtx, "1", FROM_MENU);
}

qboolean DLSSCreated() {
    return dlssObj.created;
}

NVSDK_NGX_Parameter* DLSSCapabilityParameters(VkDevice device) {
    if (!dlssObj.isInitalized || !dlssObj.pParams || dlssObj.device != device)
        return NULL;
    return dlssObj.pParams;
}

/* Set when a DLSS feature could not be created at all. Makes DLSSEnabled() report false so
   the renderer takes its ordinary non-DLSS path instead of calling into a feature that does
   not exist. Cleared in viewsize_changed(), i.e. whenever the user picks a mode. */
qboolean dlssRuntimeFailed = qfalse;

qboolean DLSSEnabled() {
    /* Not an NVIDIA device (no NVX extensions): NGX cannot initialise, and DLSSApply
       treats a missing NGX as fatal, so a pt_dlss left over in a config must not reach it. */
    if (!qvk.supports_ngx) {
        return qfalse;
    }
    if (dlssRuntimeFailed) {
        return qfalse;
    }
    if (cvar_pt_dlss->integer != 0) {
        return qtrue;
    }
    else {
        return qfalse;
    }
}

int DLSSMode() {
    return cvar_pt_dlss->integer;
}

int DLSSModeDenoise() {
    /* Without Ray Reconstruction's DLL a pt_dlss_dldn 1 left in a config would take
       Super Resolution down with it, and the menu hides RR then, so it could not be
       switched off from there. */
    return dlssRRAvailable ? cvar_pt_dlss_dldn->integer : 0;
}

float GetDLSSResolutionScale() {
    switch (cvar_pt_dlss->integer) {
        case -1:
            return .25f;
        case 1:
            return .5f;
        case 2:
            return .59f;
        case 3:
            return .66f;
        case 4:
        case 5:
            return 1.0f;
        default:
            return 1.0;
    }
}

float GetDLSSMultResolutionScale() {
    switch (cvar_pt_dlss->integer) {
    case -1:
        return (4 * .25f);
    case 1:
        return (4 * .5f);
    case 2:
        return (4 * .59f);
    case 3:
        return (4 * .66f);
    case 4: 
    case 5:
        return 1;
    default:
        return 1.0;
    }
}

// Spike: does this driver expose DLSS Frame Generation to us?
// Reads the SAME capability params as the SR/RR checks, already populated by the
// NVSDK_NGX_VULKAN_Init_with_ProjectID call in TryInit(). Purely diagnostic:
// creates no feature and changes no behaviour.
//
// NOTE: only nvsdk_ngx_defs_dlssg.h is included (see DLSS.h). The DLSS-G
// *helper* headers (nvsdk_ngx_params_dlssg.h / nvsdk_ngx_helpers_dlssg_vk.h)
// use C++ default member initializers and will not compile as C.
static void ReportOneFrameGenFeature(const char* label,
                                     const char* keyAvailable,
                                     const char* keyInitResult,
                                     const char* keyNeedsDriver,
                                     const char* keyMajor,
                                     const char* keyMinor)
{
    float available = 0.0f;
    NVSDK_NGX_Result res = NVSDK_NGX_Parameter_GetF(dlssObj.pParams, keyAvailable, &available);

    if (NVSDK_NGX_FAILED(res)) {
        Com_Printf("DLSS-G: %s -> query failed, NGX does not know this key (res=0x%08x)\n",
                   label, (unsigned)res);
        return;
    }

    Com_Printf("DLSS-G: %s available = %s\n", label, available ? "YES" : "no");

    float needsUpdatedDriver = 0.0f;
    float minMajor = 0.0f;
    float minMinor = 0.0f;

    if (NVSDK_NGX_SUCCEED(NVSDK_NGX_Parameter_GetF(dlssObj.pParams, keyNeedsDriver, &needsUpdatedDriver))
        && NVSDK_NGX_SUCCEED(NVSDK_NGX_Parameter_GetF(dlssObj.pParams, keyMajor, &minMajor))
        && NVSDK_NGX_SUCCEED(NVSDK_NGX_Parameter_GetF(dlssObj.pParams, keyMinor, &minMinor)))
    {
        Com_Printf("DLSS-G: %s min driver = %d.%d%s\n", label,
                   (int)minMajor, (int)minMinor,
                   needsUpdatedDriver ? "  (DRIVER TOO OLD)" : "");
    }
    else {
        Com_Printf("DLSS-G: %s min driver not reported\n", label);
    }

    if (!available) {
        NVSDK_NGX_Result featureInitResult = NVSDK_NGX_Result_Fail;
        if (NVSDK_NGX_SUCCEED(NVSDK_NGX_Parameter_GetI(dlssObj.pParams, keyInitResult, (int*)&featureInitResult))) {
            Com_Printf("DLSS-G: %s FeatureInitResult = 0x%08x\n", label, (unsigned)featureInitResult);
        }
    }
}

/* Number of GENERATED frames this device supports: 1 = 2x only, 3 = up to 4x.
   Filled in by ReportFrameGenSupport() at startup and read by the FG cvar clamp. */
unsigned int dlssgMaxGeneratedFrames = 1;

void ReportFrameGenSupport()
{
    if (!dlssObj.isInitalized || dlssObj.pParams == NULL) {
        Com_Printf("DLSS-G: NGX not initialised, cannot query frame generation\n");
        return;
    }

    ReportOneFrameGenFeature("FrameGeneration",
        NVSDK_NGX_Parameter_FrameGeneration_Available,
        NVSDK_NGX_Parameter_FrameGeneration_FeatureInitResult,
        NVSDK_NGX_Parameter_FrameGeneration_NeedsUpdatedDriver,
        NVSDK_NGX_Parameter_FrameGeneration_MinDriverVersionMajor,
        NVSDK_NGX_Parameter_FrameGeneration_MinDriverVersionMinor);

    ReportOneFrameGenFeature("FrameInterpolation",
        NVSDK_NGX_Parameter_FrameInterpolation_Available,
        NVSDK_NGX_Parameter_FrameInterpolation_FeatureInitResult,
        NVSDK_NGX_Parameter_FrameInterpolation_NeedsUpdatedDriver,
        NVSDK_NGX_Parameter_FrameInterpolation_MinDriverVersionMajor,
        NVSDK_NGX_Parameter_FrameInterpolation_MinDriverVersionMinor);

    /* Multi Frame Generation capability. MultiFrameCountMax is the number of GENERATED
       frames the driver will allow, so the user-facing multiplier is that plus one:
       1 -> 2x, 2 -> 3x, 3 -> 4x. The SDK says "If 1 or not set, multiframe is not
       supported", and an unsupported key leaves the out-param untouched, so seed it. */
    unsigned int maxGenerated = 1;
    NVSDK_NGX_Result resMFG = NVSDK_NGX_Parameter_GetUI(dlssObj.pParams,
        NVSDK_NGX_DLSSG_Parameter_MultiFrameCountMax, &maxGenerated);

    if (NVSDK_NGX_SUCCEED(resMFG)) {
        if (maxGenerated < 1)
            maxGenerated = 1;
        dlssgMaxGeneratedFrames = maxGenerated;
        Com_Printf("DLSS-G: MultiFrameCountMax = %u generated frame(s) -> up to %ux\n",
            maxGenerated, maxGenerated + 1);
    }
    else {
        dlssgMaxGeneratedFrames = 1;
        Com_Printf("DLSS-G: MultiFrameCountMax -> query failed (res=0x%x), assuming 2x only\n",
            (unsigned int)resMFG);
    }
}

qboolean DLSSConstructor(VkInstance _instance, VkDevice _device, VkPhysicalDevice _physDevice, const char* _pAppGuid, qboolean _enableDebug)  {

    if (dlssObj.isInitalized) {
        DLSSDeconstructor();
    }
    dlssObj.device = _device;
    dlssObj.isInitalized = qfalse;
    dlssObj.pParams = NULL;
    dlssObj.pDlssFeature = NULL;
   
    dlssObj.isInitalized = TryInit(_instance,  _physDevice, _pAppGuid, _enableDebug);

    ReportFrameGenSupport();
    DLSSPublishAvailability();  // before CheckSupport, which asks DLSSModeDenoise

    if (!CheckSupport()) {
        return qfalse;
    }

    dlssObj.created = qtrue;
    return qtrue;
}

qboolean TryInit(VkInstance _instance, VkPhysicalDevice _physDevice, const char* _pAppGuid, qboolean _enableDebug) {
    NVSDK_NGX_Result res;
    const wchar_t* dllPath = GetWC(GetFolderPath());
    const wchar_t* dataPath = GetWC("DLSSTemp/");

    NVSDK_NGX_PathListInfo pathInfo = {
        .Path = &dllPath,
        .Length = 1
    };

    NVSDK_NGX_LoggingInfo loggingInfo = {
        .LoggingCallback = &DLSSPrintCallback,
        .MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_ON
    };

    NVSDK_NGX_FeatureCommonInfo commonInfo = {
        .PathListInfo = pathInfo,
        .LoggingInfo = loggingInfo
    };

    NVSDK_NGX_EngineType engineTypeEnum = NVSDK_NGX_ENGINE_TYPE_CUSTOM;

    res = NVSDK_NGX_VULKAN_Init_with_ProjectID(_pAppGuid, engineTypeEnum, LONG_VERSION_STRING, dataPath, _instance, _physDevice, dlssObj.device, NULL, NULL, &commonInfo, NVSDK_NGX_Version_API);

    if (NVSDK_NGX_FAILED(res)) {
        Com_EPrintf("DLSS failed init with Project id: %d", res);
        return qfalse;
    }

    res = NVSDK_NGX_VULKAN_GetCapabilityParameters(&dlssObj.pParams);

    if (NVSDK_NGX_FAILED(res))
    {
        Com_EPrintf("DLSS: NVSDK_NGX_VULKAN_GetCapabilityParameters fail: %d", res);

        NVSDK_NGX_VULKAN_Shutdown1(dlssObj.device);
        dlssObj.pParams = NULL;


        return qfalse;
    }

    /* Without this NGX may keep a released feature's VRAM in its own cache. Every
       swapchain resize (alt-tab out of fullscreen) recreates DLSS-RR and DLSS-G at
       the new size; after ~10 such recreates at 3 sizes a 4K DLAA session had a
       DLSS-G create fail with 0xbad0000d (out of GPU memory) and spill to system RAM.
       Shared by every feature created from dlssObj.pParams. */
    NVSDK_NGX_Parameter_SetUI(dlssObj.pParams, NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);

    return qtrue;
}

qboolean CheckSupport() {


    if (!dlssObj.isInitalized || dlssObj.pParams == NULL) {
        return qfalse;
    }

    float minDriverVersionMajor = 0;
    float minDriverVersionMinor = 0;
    float needsUpdatedDriver = 0;
   
    NVSDK_NGX_Result res_upd = NVSDK_NGX_Parameter_GetF(dlssObj.pParams, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needsUpdatedDriver);
    NVSDK_NGX_Result res_mjr = NVSDK_NGX_Parameter_GetF(dlssObj.pParams, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &minDriverVersionMajor);
    NVSDK_NGX_Result res_mnr = NVSDK_NGX_Parameter_GetF(dlssObj.pParams, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &minDriverVersionMinor);

    if (NVSDK_NGX_SUCCEED(res_upd) && NVSDK_NGX_SUCCEED(res_mjr) && NVSDK_NGX_SUCCEED(res_mnr))
    {
        if (needsUpdatedDriver)
        {
            Com_EPrintf("DLSS: Can't load: Outdated driver. Min driver version: %.0f", minDriverVersionMinor);
            return qfalse;
        }
        else
        {
            Com_EPrintf("DLSS: Reported Min driver version: %.0f", minDriverVersionMinor);
        }
    }
    else
    {
        Com_EPrintf("DLSS: Minimum driver version was not reported");
    }
    
    NVSDK_NGX_Result featureInitResult;
    NVSDK_NGX_Result res;
    float isDlssSupported = 0;
    bool dldenoise = DLSSModeDenoise() == 1;

    if (!dldenoise) {
        res = NVSDK_NGX_Parameter_GetF(dlssObj.pParams, NVSDK_NGX_Parameter_SuperSampling_Available, &isDlssSupported);
    }
    else {
        res = NVSDK_NGX_Parameter_GetF(dlssObj.pParams, NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &isDlssSupported);
    }    

    if (NVSDK_NGX_FAILED(res) || !isDlssSupported) {

        if (!dldenoise) {
            res = NVSDK_NGX_Parameter_GetI(dlssObj.pParams, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, (int*)&featureInitResult);
        }
        else {
            res = NVSDK_NGX_Parameter_GetI(dlssObj.pParams, NVSDK_NGX_Parameter_SuperSamplingDenoising_FeatureInitResult, (int*)&featureInitResult);
        }
        
        if (NVSDK_NGX_SUCCEED(res))
        {
            Com_EPrintf("DLSS: Not available on this hardware/platform. FeatureInitResult=%d", (int)(featureInitResult));
        }

        return qfalse;
    }

    return qtrue;
}

/* THE D3D12 RENDERER'S NGX INSTANCE (d3d12/ngx.c) in TryInit's place. The capability
   block is NGX's own type whichever API made it, so everything that only reads it -
   CheckSupport, DLSSPublishAvailability (and so DLSSModeDenoise), DLSSDescribeFeature -
   works from it unchanged. The Vulkan entry points (ValidateDLSSFeature, DLSSApply,
   DLSSDeconstructor's releases) are never reached while it stands: the D3D12 renderer
   holds its own feature handle, and lets go with NULL (isInitalized false again) before
   it shuts its instance down. True when the mode pt_dlss_dldn asks for is supported. */
qboolean DLSSAdoptParameters(NVSDK_NGX_Parameter* params) {
    dlssObj.device = VK_NULL_HANDLE;
    dlssObj.pParams = params;
    dlssObj.pDlssFeature = NULL;
    dlssObj.isInitalized = params != NULL ? qtrue : qfalse;

    DLSSPublishAvailability();  // before CheckSupport, which asks DLSSModeDenoise

    dlssObj.created = CheckSupport();
    return dlssObj.created;
}

void DLSSDeconstructor() {
    if (dlssObj.isInitalized) {
        vkpt_device_wait_idle();

        /* The frame generation feature shares dlssObj.pParams and the NGX instance, so
           it MUST be released before NGX is shut down. Leaving it alive here leaked the
           handle across a vid_restart and left NGX in a state where the next
           NGX_VULKAN_CREATE_DLSS_EXT failed outright ("Internal error of Nvidia DLSS").
           A vid_restart is easy to hit: several CVAR_REFRESH cvars trigger one. */
        DestroyDLSSGFeature();
        /* DLSS 5 lives on this NGX instance too: its feature and parameter block. */
        DLSS5_ReleaseNGX();

        if (dlssObj.pDlssFeature != NULL) {
            DestroyDLSSFeature();
        }

        NVSDK_NGX_VULKAN_DestroyParameters(dlssObj.pParams);
        // all instances, as the deprecated NVSDK_NGX_VULKAN_Shutdown() did
        NVSDK_NGX_VULKAN_Shutdown1(NULL);

        dlssObj.pParams = NULL;
        dlssObj.isInitalized = qfalse;
        dlssObj.device = NULL;
        dlssObj.created = qfalse;       
    }
}

void DestroyDLSSFeature() {
    Q_assert(dlssObj.pDlssFeature != NULL);

    vkpt_device_wait_idle();

    NVSDK_NGX_Result res = NVSDK_NGX_VULKAN_ReleaseFeature(dlssObj.pDlssFeature);
    dlssObj.pDlssFeature = NULL;

    if (NVSDK_NGX_FAILED(res))
    {
        Com_EPrintf("DLSS: NVSDK_NGX_VULKAN_ReleaseFeature fail: %d", (int)res);
    }
}

NVSDK_NGX_PerfQuality_Value ToNGXPerfQuality()
{
    NVSDK_NGX_PerfQuality_Value myValue;

    switch (cvar_pt_dlss->integer)
    {
    case -1:
        myValue = NVSDK_NGX_PerfQuality_Value_UltraPerformance;
        break;
    case 1:
        myValue = NVSDK_NGX_PerfQuality_Value_MaxPerf;   
        break;
    case 2:
        myValue = NVSDK_NGX_PerfQuality_Value_Balanced; 
        break;
    case 3:
        myValue = NVSDK_NGX_PerfQuality_Value_MaxQuality;  
        break;
    case 4:
    case 5:
        myValue = NVSDK_NGX_PerfQuality_Value_DLAA;
        break;
    default:
        myValue = NVSDK_NGX_PerfQuality_Value_Balanced;        
        break;
    }

    return myValue;
}

qboolean IsDLSSAvailable() {
    return dlssObj.isInitalized && dlssObj.pParams != NULL;
}

#ifdef _WIN32
static qboolean DLSSFeatureFilePresent(const char* folder, const char* dll)
{
    return !os_access(va("%s\\%s", folder, dll), F_OK);
}
#else
/* Linux's runtimes are libnvidia-ngx-dlss.so.<version> for nvngx_dlss.dll, and
   dlssd and dlssg likewise; whichever version is beside the binary will do. */
static qboolean DLSSFeatureFilePresent(const char* folder, const char* dll)
{
    char        prefix[64];
    size_t      len;
    DIR         *dir;
    struct dirent *entry;
    qboolean    found = qfalse;

    // "nvngx_dlss.dll" -> "libnvidia-ngx-dlss.so"
    len = Q_snprintf(prefix, sizeof(prefix), "libnvidia-ngx-%.*s.so", (int)strlen(dll) - 10, dll + 6);

    if (!(dir = opendir(folder)))
        return qfalse;

    while (!found && (entry = readdir(dir)))
        if (!strncmp(entry->d_name, prefix, len) && (entry->d_name[len] == 0 || entry->d_name[len] == '.'))
            found = qtrue;

    closedir(dir);
    return found;
}
#endif

static qboolean DLSSFeatureAvailable(const char* folder, const char* dll, const char* ngxKey)
{
    float available = 0.0f;

    if (!qvk.supports_ngx || !DLSSFeatureFilePresent(folder, dll))
        return qfalse;

    // NGX not up (it starts only with pt_dlss on): the DLL is all there is to go by
    if (!dlssObj.isInitalized || dlssObj.pParams == NULL)
        return qtrue;

    // a key this NGX does not know: leave it to the feature's own creation
    if (NVSDK_NGX_FAILED(NVSDK_NGX_Parameter_GetF(dlssObj.pParams, ngxKey, &available)))
        return qtrue;

    return available ? qtrue : qfalse;
}

/* WHAT THE MENU OFFERS. The DLSS DLLs are not shipped (release.yml refuses to package
   them): players put nvngx_dlss.dll (Super Resolution), nvngx_dlssd.dll (Ray
   Reconstruction) and nvngx_dlssg.dll (Frame Generation) beside q2rtx.exe. q2rtx.menu
   shows each only when its DLL is there on an NVIDIA GPU and, once NGX is up, NGX says
   this GPU and driver can run it - frame generation wants an RTX 40 or later. A
   setting left on in a config for one that is not there counts as off
   (DLSSModeDenoise, DLSSGEnabled; Super Resolution falls back by itself through
   dlssRuntimeFailed). Published from init_vulkan after every device creation, and
   again once NGX is up. */
void DLSSPublishAvailability(void)
{
    char* folder = GetFolderPath();
    qboolean sr = DLSSFeatureAvailable(folder, "nvngx_dlss.dll", NVSDK_NGX_Parameter_SuperSampling_Available);

    dlssRRAvailable = DLSSFeatureAvailable(folder, "nvngx_dlssd.dll", NVSDK_NGX_Parameter_SuperSamplingDenoising_Available);
    dlssFGAvailable = DLSSFeatureAvailable(folder, "nvngx_dlssg.dll", NVSDK_NGX_Parameter_FrameGeneration_Available);
    free(folder);

    Cvar_FullSet("pt_dlss_available", sr ? "1" : "0", CVAR_ROM, FROM_CODE);
    Cvar_FullSet("pt_dlss_dldn_available", dlssRRAvailable ? "1" : "0", CVAR_ROM, FROM_CODE);
    Cvar_FullSet("pt_dlss_fg_available", dlssFGAvailable ? "1" : "0", CVAR_ROM, FROM_CODE);
    // DLSS 5: its DLL and, NGX up, whether this GPU can run it (RTX 50 today)
    DLSS5_PublishAvailability();
    // an older config's TAA and denoiser under RR, once NGX has said RR runs here
    DlssRayReconstructionUpgrade();
}

/* THE MODEL (pt_dlss_model for Super Resolution, pt_dlss_rr_model for Ray Reconstruction):
   the NGX preset to ask for, by number (A = 1). Measured 2026-12-23 on the 310.7.128 /
   310.9.1 DLLs and on 310.9.16, whose pictures are identical (5070 Ti, 4K output,
   ms at performance / DLAA):

     Super Resolution     E, F  CNN                 0.8 / 1.2
                          J, K  transformer 1       1.5 / 1.8
                          L     transformer 2       2.5 / 7.4   made for ultra-performance
                          M     transformer 2       2.1 / 5.6
     Ray Reconstruction   D, E  transformer 1       3.4 / 13.7
                          F     transformer 2       3.7 / 11.4

   A preset the DLL does not have is NOT an error: it runs its default instead and only
   DLSSTemp/nvngx*.log says so. RR's CNN models (A-C) are gone that way - asking for them
   gives F's picture bit for bit - so they are not offered. Anything not in the table counts
   as 0, the newest, rather than as whatever the DLL makes of it.

   The numbers mean different models for the two features (F is a CNN in one and the newest
   transformer in the other), hence two cvars. */
static unsigned int DLSSModelPreset(qboolean rr)
{
    if (rr) {
        const int model = cvar_pt_dlss_rr_model ? cvar_pt_dlss_rr_model->integer : 0;
        if (model == NVSDK_NGX_RayReconstruction_Hint_Render_Preset_D
            || model == NVSDK_NGX_RayReconstruction_Hint_Render_Preset_E)
            return (unsigned int)model;
        return NVSDK_NGX_RayReconstruction_Hint_Render_Preset_F;
    }

    const int model = cvar_pt_dlss_model ? cvar_pt_dlss_model->integer : 0;
    switch (model) {
    case -1:    // NVIDIA's own choice for the quality mode
        return NVSDK_NGX_DLSS_Hint_Render_Preset_Default;
    case NVSDK_NGX_DLSS_Hint_Render_Preset_E:
    case NVSDK_NGX_DLSS_Hint_Render_Preset_F:
    case NVSDK_NGX_DLSS_Hint_Render_Preset_J:
    case NVSDK_NGX_DLSS_Hint_Render_Preset_K:
    case NVSDK_NGX_DLSS_Hint_Render_Preset_L:
    case NVSDK_NGX_DLSS_Hint_Render_Preset_M:
        return (unsigned int)model;
    default:
        return ToNGXPerfQuality() == NVSDK_NGX_PerfQuality_Value_UltraPerformance
            ? NVSDK_NGX_DLSS_Hint_Render_Preset_L : NVSDK_NGX_DLSS_Hint_Render_Preset_M;
    }
}

// the model of the feature DLSSDescribeFeature would describe now: both renderers remake
// theirs when it is not the one they made it with
unsigned int DLSSActiveModelPreset(void)
{
    return DLSSModelPreset(DLSSModeDenoise() == 1 ? qtrue : qfalse);
}

/* A new model needs no renderer restart, only a new feature, which the next evaluation
   makes. After a failed creation it is also a reason to try again, as a new pt_dlss is. */
static void DlssModelChanged(cvar_t* self)
{
    if (dlssRuntimeFailed) {
        dlssRuntimeFailed = qfalse;
        recreateSwapChain = qtrue;
    }

    const unsigned int preset = DLSSModelPreset(self == cvar_pt_dlss_rr_model ? qtrue : qfalse);
    if (preset)
        Com_Printf("%s: DLSS preset %c\n", self->name, 'A' + (int)preset - 1);
    else
        Com_Printf("%s: the DLL's own choice for the quality mode\n", self->name);
}

qboolean AreSameDLSSFeatureValues(struct DLSSRenderResolution resObject) {

    if (dlssModeChanged) {
        dlssModeChanged = qfalse;
        return qfalse;
    }
    qboolean res = ((dlssObj.prevDlssFeatureValues.renderWidth == resObject.inputWidth &&
        dlssObj.prevDlssFeatureValues.renderHeight == resObject.inputHeight &&
        dlssObj.prevDlssFeatureValues.upscaledWidth == resObject.outputWidth &&
        dlssObj.prevDlssFeatureValues.upscaledHeight == resObject.outputHeight &&
        dlssObj.prevDlssFeatureValues.preset == DLSSActiveModelPreset()) ? qtrue : qfalse);

    return res;
}

void SaveDLSSFeatureValues(struct DLSSRenderResolution resObject) 
{
    PrevDlssFeatureValues newObj = {
        .renderWidth = resObject.inputWidth,
        .renderHeight = resObject.inputHeight,
        .upscaledWidth = resObject.outputWidth,
        .upscaledHeight = resObject.outputHeight,
        .preset = DLSSActiveModelPreset()
    };
    dlssObj.prevDlssFeatureValues = newObj;
}

/* What DLSS is handed, in pixels: DLAA renders at the output size, and the input is
   never wider than the output. get_render_extent() rounds the render width up to even,
   so at a 100% render scale an odd-width window renders one column more than it outputs
   - 3438 in for 3437 out - and NGX refuses to create the feature ("Input dimensions ...
   must be <= output dimensions"), which switches DLSS off until pt_dlss is changed.
   Photo mode pins the scale at 100%, and the player setup preview opened from it runs
   DLSS at that scale: Matt, "stuck with the denoiser off even though RR looks like it
   was turned on in the menu". The spare column is simply not handed over. */
void DLSSClampResolution(struct DLSSRenderResolution* resObject) {
    if (ToNGXPerfQuality() == NVSDK_NGX_PerfQuality_Value_DLAA) {
        resObject->outputWidth = resObject->inputWidth;
        resObject->outputHeight = resObject->inputHeight;
    }

    if (resObject->inputWidth > resObject->outputWidth)
        resObject->inputWidth = resObject->outputWidth;
    if (resObject->inputHeight > resObject->outputHeight)
        resObject->inputHeight = resObject->outputHeight;
}

/* DYNAMIC RESOLUTION (11-06). The feature is made for the largest render extent
   the frame can have without a settings change (vkpt_dlss_input_capacity: DRS's
   top scale, else viewsize), or the frame's own where that is larger, and each
   evaluation names the frame's extent as InRenderSubrectDimensions - the DLSS
   guide's dynamic resolution. Until then it was made for the frame's extent, so
   every DRS step (and the first frame after photo mode, when DLSS ran in it)
   remade it behind an idle wait. `resObject` is the frame's, clamped. */
void DLSSFeatureResolution(struct DLSSRenderResolution* resObject) {
    int width, height;
    vkpt_dlss_input_capacity(&width, &height);
    if (resObject->inputWidth < width)
        resObject->inputWidth = width;
    if (resObject->inputHeight < height)
        resObject->inputHeight = height;
    DLSSClampResolution(resObject);
}

/* The feature for this resolution and the current settings: Super Resolution's and Ray
   Reconstruction's creation parameters, and the preset and denoiser hints the creation
   reads from `params`. Returns whether it is Ray Reconstruction (DLSSModeDenoise).
   ValidateDLSSFeature creates it through NGX's Vulkan helpers, the D3D12 renderer
   (d3d12/frontend.c) through its D3D12 ones. */
qboolean DLSSDescribeFeature(struct DLSSRenderResolution resObject, NVSDK_NGX_Parameter* params,
                             NVSDK_NGX_DLSS_Create_Params* sr, NVSDK_NGX_DLSSD_Create_Params* rr) {
    NVSDK_NGX_DLSSD_Create_Params denoiseParm = {
        .InWidth = resObject.inputWidth,
        .InHeight = resObject.inputHeight,
        .InTargetWidth = resObject.outputWidth,
        .InTargetHeight = resObject.outputHeight,
        .InPerfQualityValue = ToNGXPerfQuality(),
		.InDenoiseMode = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified,
		.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Unpacked,
		.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_Linear                   
        
    };

    NVSDK_NGX_DLSS_Create_Params dlssParams = {
        .Feature = {.InWidth = resObject.inputWidth,
                     .InHeight = resObject.inputHeight,
                     .InTargetWidth = resObject.outputWidth,
                     .InTargetHeight = resObject.outputHeight,
                     .InPerfQualityValue = ToNGXPerfQuality()
                   }
    };

    // Motion vectors are produced at render resolution (the extent_render corner of IMG_WIDTH_TAA)
    // and are NOT jittered - primary_rays.rgen reprojects unjittered positions, and the
    // jitter is reported separately through InJitterOffset. So MVLowRes on, MVJittered off.
    int DlssCreateFeatureFlags = NVSDK_NGX_DLSS_Feature_Flags_None;
    DlssCreateFeatureFlags |= NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;

    // NVSDK_NGX_DLSS_Feature_Flags_Reserved_0 is exactly that - reserved (see
    // nvsdk_ngx_defs.h). Setting it is undefined behaviour, so it is not set here.

    // IsHDR is required by both features: the colour handed to DLSS is VKPT_IMG_TAA_OUTPUT,
    // which is linear HDR from before tone mapping (DLSS Programming Guide 3.5). It
    // describes the input colour space and is NOT an exposure control - Ray Reconstruction
    // refuses to be created without it ("Error: HDR Color required" from
    // NgxSwinDenoiser::CreateDldnInstance).
    //
    // AutoExposure is a different matter: that one really is unsupported by Ray
    // Reconstruction (RR integration guide 3.7 says to ignore 3.9 Exposure Parameter,
    // 3.10 Auto Exposure and 3.11 Additional Sharpening), so it is only set for
    // Super Resolution.
    int SuperSamplingCreateFlags = DlssCreateFeatureFlags
                                 | NVSDK_NGX_DLSS_Feature_Flags_IsHDR
                                 | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;

    int RayReconstructionCreateFlags = DlssCreateFeatureFlags
                                 | NVSDK_NGX_DLSS_Feature_Flags_IsHDR;

    dlssParams.InFeatureCreateFlags = SuperSamplingCreateFlags;
    denoiseParm.InFeatureCreateFlags = RayReconstructionCreateFlags;

    bool denoiseMode = DLSSModeDenoise() == 1;

    // the model (pt_dlss_model / pt_dlss_rr_model). Creation reads only the hint of the
    // quality mode it is for, so every mode gets this one
    const unsigned int srPreset = DLSSModelPreset(qfalse);
    const unsigned int rrPreset = DLSSModelPreset(qtrue);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, srPreset);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality, srPreset);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality, srPreset);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced, srPreset);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance, srPreset);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance, srPreset);

    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA, rrPreset);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraQuality, rrPreset);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality, rrPreset);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced, rrPreset);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance, rrPreset);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance, rrPreset);
    
    //NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_Hint_UseFireflySwatter, 1.0f);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_Denoise, 1);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Denoise_Mode, NVSDK_NGX_DLSS_Denoise_Mode_DLUnified);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Roughness_Mode, NVSDK_NGX_DLSS_Roughness_Mode_Unpacked);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_Use_HW_Depth, NVSDK_NGX_DLSS_Depth_Type_Linear);

    *sr = dlssParams;
    *rr = denoiseParm;
    return denoiseMode ? qtrue : qfalse;
}

qboolean ValidateDLSSFeature(VkCommandBuffer cmd, struct DLSSRenderResolution resObject) {
    if (!dlssObj.isInitalized || dlssObj.pParams == NULL) {
        /* Both early returns here used to be silent, so a failure to CREATE and a refusal
           to TRY were indistinguishable in the log - and the caller turned either one into
           the same fatal error. Name them. */
        Com_EPrintf("DLSS: not creating a feature - NGX %s\n",
            !dlssObj.isInitalized ? "is not initialized" : "has no parameter block");
        return qfalse;
    }

    /* THE FEATURE HANDLE MUST BE CHECKED, NOT JUST THE CACHED RESOLUTION.

       AreSameDLSSFeatureValues() compares the requested resolution against values saved by
       the last successful create, and those values are file-scope state that SURVIVES a
       renderer restart. pDlssFeature does not - it dies with the device. So after a
       vid_restart that came back to a resolution the cache already knew, this returned
       "already valid" for a feature that no longer existed, DLSSApply() found a NULL handle
       and killed the game with a fatal error.

       Same shape as the FG timeline semaphore surviving a restart: device-lifetime objects
       and the static state describing them have to agree, and the handle is the one that
       tells the truth. */
    if (dlssObj.pDlssFeature != NULL && AreSameDLSSFeatureValues(resObject)) {
        return qtrue;
    }

    // NOTE: the resolution is recorded only after a *successful* create, further down.
    // Saving it up front meant a single failed creation was cached as the current state,
    // so AreSameDLSSFeatureValues() short-circuited every later call and the feature was
    // never retried - turning any transient failure into a permanent fatal error.
    if (dlssObj.pDlssFeature != NULL) {
        DestroyDLSSFeature();
    }


    NVSDK_NGX_DLSSD_Create_Params denoiseParm;
    NVSDK_NGX_DLSS_Create_Params dlssParams;
    bool denoiseMode = DLSSDescribeFeature(resObject, dlssObj.pParams, &dlssParams, &denoiseParm);

    // only one phys device
    uint32_t creationNodeMask = 1;
    uint32_t visibilityNodeMask = 1;

    NVSDK_NGX_Result res;

    // NGX_VULKAN_CREATE_DLSS_EXT / NGX_VULKAN_CREATE_DLSSD_EXT1 already call
    // NVSDK_NGX_VULKAN_CreateFeature(1) internally with the right feature id. Calling
    // CreateFeature again afterwards created a *second* feature and overwrote the
    // handle, leaking the first one on every resolution / mode change, and left `res`
    // describing the handle that had just been thrown away.
    if (!denoiseMode) {
        res = NGX_VULKAN_CREATE_DLSS_EXT(cmd, creationNodeMask, visibilityNodeMask, &dlssObj.pDlssFeature, dlssObj.pParams, &dlssParams);
    }
    else {
        res = NGX_VULKAN_CREATE_DLSSD_EXT1(dlssObj.device, cmd, creationNodeMask, visibilityNodeMask, &dlssObj.pDlssFeature, dlssObj.pParams, &denoiseParm);
    }
  
    dlssLastCreateResult = res;
    if (NVSDK_NGX_FAILED(res))
    {
        // The NGX feature logs in the data path (DLSSTemp/) carry the actual reason,
        // e.g. "Error: HDR Color required" from NgxSwinDenoiser::CreateDldnInstance.
        Com_EPrintf("DLSS: %s feature create failed: 0x%08x - see DLSSTemp/nvngx*.log\n",
            denoiseMode ? "RayReconstruction" : "SuperSampling", (unsigned int)res);

        /* A failed vkAllocateMemory inside NGX comes back as FAIL_PlatformError
           (0xbad00002) and its logs say nothing (GitHub #53; probe 12-12) - so give the
           memory figures, which are what tell that case apart. */
        if (com_vram_usage) {
            uint64_t budget = 0;
            const uint64_t used = com_vram_usage(&budget);
            Com_EPrintf("DLSS: video memory %.2f of %.2f GB in use, screen images %ux%u, "
                "feature %ux%u -> %ux%u.%s\n",
                used / 1073741824.0, budget / 1073741824.0,
                qvk.extent_screen_images.width, qvk.extent_screen_images.height,
                resObject.inputWidth, resObject.inputHeight,
                resObject.outputWidth, resObject.outputHeight,
                (res == NVSDK_NGX_Result_FAIL_PlatformError || res == NVSDK_NGX_Result_FAIL_OutOfGPUMemory)
                ? " On Vulkan this code means NGX could not allocate video memory." : "");
        }

        dlssObj.pDlssFeature = NULL;
        return qfalse;
    }

    SaveDLSSFeatureValues(resObject);

    return qtrue;
}

/* No feature could be created: DLSS switches itself off (DLSSEnabled) until pt_dlss is
   changed. NOT FATAL. This used to be Com_Error(ERR_FATAL, ...), so any transient
   failure to produce a DLSS feature killed the game outright - and the reproducible one
   was a vid_restart, which a DLSS quality-mode change performs every single time
   (viewsize_changed() toggles vid_rtx). Losing upscaling is a degraded picture; losing
   the process is a crash. Switch DLSS off, say why, and keep running. The renderer
   targets are rebuilt because DLSSEnabled() feeds extent_taa_images.

   dlssRuntimeFailed is cleared whenever the user changes pt_dlss, so this is a fallback
   rather than a latch - re-picking a mode retries the creation. */
void DLSSFeatureFailed(void) {
    static qboolean warned = qfalse;
    if (!warned) {
        warned = qtrue;
        Com_EPrintf("DLSS: no feature could be created, so DLSS is switching itself "
            "off rather than aborting. Re-select a DLSS mode to retry. See the "
            "reason above and DLSSTemp/nvngx*.log.\n");
    }
    dlssRuntimeFailed = qtrue;
    recreateSwapChain = qtrue;
}

/* pt_dlss_debug - THE ONE TABLE BOTH RENDERERS SHOW.

   The menu row (baseq2/q2rtx.menu, "DLSS Debug") lists exactly these values with these
   names; keep the three in step. Values are stable - a gap is a view that was removed -
   so a saved pt_dlss_debug keeps meaning the same image.

   There used to be three lists that disagreed: DLSSDescribeEvaluation's 1..22 (fed to
   DLSS as its COLOUR input, which is all D3D12 ever showed, filtered by RR), main.c's
   GetDLSSImage 1..36 (blitted raw on Vulkan) and the menu's 44 labels from an older
   numbering (2026-11-06: "normal" was 8, which is the colour-before-transparency guide).
   Removed then: 13 (a second PT_DLSS_MOTION), 14 ASVGF_HIST_COLOR_HF and 21
   HQ_COLOR_INTERLEAVED (A-SVGF; not written under RR), 18 TAA_OUTPUT (= 16 under RR,
   and on D3D12 the name stands for the finished picture), 23 PT_COLOR_LF_SH (A-SVGF's SH
   channel), 24-28 (R32_UINT / RG32_UINT images: vkCmdBlitImage cannot copy an integer
   image to the swapchain, so those never showed anything), and the _B halves of the A/B
   pairs - those swap every frame, so "A" and "B" each flickered between this frame and
   the last one. `pair` views show this frame's image of the pair.

   The view is shown RAW on both renderers (Vulkan: GetDLSSImage's blit; D3D12: world.c's
   display image) and DLSS keeps its real colour input, so switching back to 0 does not
   leave RR a history full of normals. */
typedef struct {
    int value;
    int image;      // VKPT_IMG_*; for a pair, its _A
    int pair;
} dlss_debug_view_t;

static const dlss_debug_view_t dlss_debug_views[] = {
    { 1,  VKPT_IMG_DLSS_REFLECT_MOTION,     0 },
    { 2,  VKPT_IMG_DLSS_ALBEDO,             0 },
    { 3,  VKPT_IMG_DLSS_ROUGHNESS,          0 },
    { 4,  VKPT_IMG_DLSS_NORMAL,             0 },
    { 5,  VKPT_IMG_DLSS_SPECULAR_ALBEDO,    0 },
    { 6,  VKPT_IMG_DLSS_DEPTH,              0 },
    { 7,  VKPT_IMG_PT_DLSS_MOTION,          0 },
    { 8,  VKPT_IMG_DLSS_BEFORE_TRANSPARENT, 0 },
    { 9,  VKPT_IMG_DLSS_RAYLENGTH_DIFFUSE,  0 },
    { 10, VKPT_IMG_DLSS_RAYLENGTH_SPECULAR, 0 },
    { 11, VKPT_IMG_PT_TRANSPARENT,          0 },
    { 12, VKPT_IMG_PT_MOTION,               0 },
    { 15, VKPT_IMG_PT_SHADING_POSITION,     0 },
    { 16, VKPT_IMG_FLAT_COLOR,              0 },
    { 17, VKPT_IMG_FLAT_MOTION,             0 },
    { 19, VKPT_IMG_PT_THROUGHPUT,           0 },
    { 20, VKPT_IMG_PT_BOUNCE_THROUGHPUT,    0 },
    { 22, VKPT_IMG_DLSS_REFLECTED_ALBEDO,   0 },
    { 23, VKPT_IMG_DLSS_RESPONSIVITY,       0 }, // responsivity mask, pt_dlss_animated_responsive (red)
    { 24, VKPT_IMG_DLSS_PARTICLE_LAYER,     0 }, // RR's transparency layer, pt_dlss_particle_layer (x STORAGE_SCALE_HDR)
    { 25, VKPT_IMG_DLSS_PARTICLE_MOTION,    0 }, // its motion vectors, pt_dlss_particle_layer 2 (blue = a vector)
    { 30, VKPT_IMG_PT_VISBUF_BARY_A,        1 },
    { 32, VKPT_IMG_PT_BASE_COLOR_A,         1 },
    { 34, VKPT_IMG_PT_METALLIC_A,           1 },
    { 36, VKPT_IMG_PT_VIEW_DEPTH_A,         1 },
};

int DLSSDebugImage(int* pair) {
    const int debug = Cvar_Get("pt_dlss_debug", "0", CVAR_ARCHIVE)->integer;
    for (int i = 0; debug != 0 && i < (int)LENGTH(dlss_debug_views); i++) {
        if (dlss_debug_views[i].value == debug) {
            if (pair)
                *pair = dlss_debug_views[i].pair;
            return dlss_debug_views[i].image;
        }
    }
    if (pair)
        *pair = 0;
    return -1;
}

/* What this frame's evaluation hands DLSS beyond the fixed images (DLSSEvaluation in
   DLSS.h), from the cvars and the frame's matrices. DLSSApply's, and the D3D12
   renderer's. */
void DLSSDescribeEvaluation(const vec2 jitterOffset, DLSSEvaluation* ev) {
    memset(ev, 0, sizeof(*ev));

    // Always the real colour: pt_dlss_debug's view is blitted raw instead (DLSSDebugImage).
    ev->color_image = VKPT_IMG_TAA_OUTPUT;

    // Jitter.
    //
    // The programming guide (3.7.3) asks for "the jitter applied to the projection
    // matrix". Q2RTX never jitters a projection matrix - primary_rays.rgen samples at
    // (pixel_centre + sub_pixel_jitter) instead. Those are not the same sign: sampling
    // toward +j makes scene content land at -j in the image, so the equivalent
    // projection jitter is -sub_pixel_jitter. Hence the negation, which is also what
    // stock Q2RTX did.
    //
    // The axes themselves already agree and need no per-component flip: the jitter is in
    // y-down pixel space (image_position is a launch index) and projection_view_to_screen
    // produces y-down UVs, which is why asvgf_temporal.comp can add motion.xy straight
    // onto a y-down pixel coordinate.
    //
    // To settle it empirically rather than by argument, the development nvngx_dlssd.dll
    // remaps the jitter live: CTRL+ALT+F9 cycles the configurations in the SDK's
    // utils/DLSS_Debug_Jitter_Configs.txt (0 = as sent, 9 = negate Y, 10 = negate X,
    // 11 = negate both) and CTRL+ALT+F10 swaps X and Y. Set pt_dlss_jitter_sign 1 first
    // so the engine sends the raw offset, then cycle.
    float jitterSign = (float)Cvar_Get("pt_dlss_jitter_sign", "-1", CVAR_ARCHIVE)->integer;
    if (jitterSign != 1.0f && jitterSign != -1.0f)
        jitterSign = 1.0f;

    ev->jitter_x = jitterOffset[0] * jitterSign;
    ev->jitter_y = jitterOffset[1] * jitterSign;

    ev->diffuse_hit_distance = (cvar_pt_dlss_diff_hitdist != NULL)
        && cvar_pt_dlss_diff_hitdist->integer != 0;

    ev->reflected_albedo = (cvar_pt_dlss_reflected_albedo != NULL)
        && cvar_pt_dlss_reflected_albedo->integer != 0;

    // pt_dlss_bt_guide 2: leave the colour-before-transparency guide out (RR guide 3.4.11
    // calls it optional). 0 and 1 choose what the shaders put in it - see global_ubo.h.
    ev->before_transparency = !(cvar_pt_dlss_bt_guide != NULL && cvar_pt_dlss_bt_guide->integer == 2);

    // pt_dlss_spec_motion - see InitDLSSCvars. The matrices are "row major, left
    // multiplication" per RR guide 3.4.9; as the DLSS-G code below explains, a row-vector
    // matrix stored row-major is the same 16 floats as this tree's column-vector matrices
    // stored column-major, so V and P go over without a transpose.
    const int specMotion = (cvar_pt_dlss_spec_motion != NULL) ? cvar_pt_dlss_spec_motion->integer : 0;
    ev->matrices = (specMotion == 1 || specMotion == 2)
        && (cvar_pt_projection == NULL || cvar_pt_projection->integer == PROJECTION_RECTILINEAR);
    if (ev->matrices) {
        const QVKUniformBuffer_t* ubo = &vkpt_refdef.uniform_buffer;
        memcpy(ev->world_to_view, *ubo->V, sizeof(ev->world_to_view));
        memcpy(ev->view_to_clip, *ubo->P, sizeof(ev->view_to_clip));

        /* ubo->P's depth row is z/w = (f+n)/(f-n) + 2fn/((f-n) z), which spans 1.0005..3 and
           is used for nothing - see pt_dlss_fg_proj below. RR is created with LINEAR depth
           (view-space z), so hand it a standard D3D-style row instead, z/w = 0 at the near
           plane and 1 at the far one. Column-major: row 2 is elements 2, 6, 10, 14. */
        const float zn = vkpt_refdef.z_near, zf = vkpt_refdef.z_far;
        ev->view_to_clip[2] = 0.0f;
        ev->view_to_clip[6] = 0.0f;
        ev->view_to_clip[10] = zf / (zf - zn);
        ev->view_to_clip[14] = -zf * zn / (zf - zn);

        if (cvar_pt_dlss_rr_mat_yflip != NULL && cvar_pt_dlss_rr_mat_yflip->integer) {
            // row 1: elements 1, 5, 9, 13
            for (int c = 0; c < 4; c++)
                ev->view_to_clip[c * 4 + 1] = -ev->view_to_clip[c * 4 + 1];
        }
    }
    ev->reflection_motion = specMotion != 3 && !(ev->matrices && specMotion == 1);

    /* pt_dlss_animated_responsive: RR2's responsivity mask, which checkerboard_interleave.comp
       writes into DLSS_RESPONSIVITY every frame (non-zero only on texinfo animations and
       security-camera screens, see primary_rays.rgen). Not in the 310.6 helpers, so both
       renderers set "DLSSD.ResponsivityMask" by name - and to NULL when it is off, since the
       parameter block outlives the frame. */
    ev->responsivity_mask = cvar_pt_dlss_animated_responsive != NULL
        && cvar_pt_dlss_animated_responsive->value > 0.0f;

    /* pt_dlss_particle_layer: RR's transparency layer (guide 3.4.10) - the particles,
       beams, sprites and explosions, upscaled but not denoised, and kept out of the
       colour. The UBO holds the resolved value (main.c: 0 unless RR denoises a live
       frame with full-resolution fields), which is also what the shaders wrote by, so
       the colour and the layer always agree. NULL when off: the helpers set every
       parameter on every evaluate. */
    const float particle_layer = vkpt_refdef.uniform_buffer.pt_dlss_particle_layer;
    ev->particle_layer = particle_layer > 0.0f;
    ev->particle_motion = particle_layer >= 2.0f;
}

// the format each image DLSSApply may hand over has (LIST_IMAGES)
static VkFormat DLSSImageFormat(int image) {
    switch (image) {
    case VKPT_IMG_DLSS_REFLECT_MOTION: return VK_FORMAT_R32G32_SFLOAT;
    case VKPT_IMG_DLSS_DEPTH:          return VK_FORMAT_R32_SFLOAT;
    default:                           return VK_FORMAT_R16G16B16A16_SFLOAT;
    }
}

NVSDK_NGX_Resource_VK ToNGXResource(VkImage image, VkImageView imageView, NVSDK_NGX_Dimensions size, VkFormat format, bool withWriteAccess) {
    VkImageSubresourceRange subresourceRange = {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };

    
    return NVSDK_NGX_Create_ImageView_Resource_VK(imageView, image, subresourceRange, format, size.Width, size.Height, withWriteAccess);
}

NVSDK_NGX_Resource_VK ToNGXBufferResource(VkBuffer buffer, size_t bufferSize, bool withWriteAccess) {
    return NVSDK_NGX_Create_Buffer_Resource_VK(buffer, bufferSize, withWriteAccess);
}

void DLSSApply(VkCommandBuffer cmd,  QVK_t qvk, struct DLSSRenderResolution resObject, vec2 jitterOffset, float timeDelta, qboolean resetAccum) {
    if (!IsDLSSAvailable())
    {
        Com_Error(ERR_FATAL, "Nvidia DLSS is not supported (or DLSS dynamic library files are notfound). Check availability before usage.");
    }

    DLSSClampResolution(&resObject);

    // the feature: for the largest render extent; this frame's is a sub-rectangle
    struct DLSSRenderResolution featureRes = resObject;
    DLSSFeatureResolution(&featureRes);
    ValidateDLSSFeature(cmd, featureRes);

    if (dlssObj.pDlssFeature == NULL)
    {
        /* No video memory for it (#53): the screen images give back their photo-mode
           or DRS headroom, remade at the next frame's start, and that frame tries the
           feature again (the failed resolution is not cached). Only when there is no
           headroom left does DLSS switch itself off. This frame goes without. */
        if (cvar_pt_dlss_vram_retry && cvar_pt_dlss_vram_retry->integer
            && (dlssLastCreateResult == NVSDK_NGX_Result_FAIL_PlatformError
                || dlssLastCreateResult == NVSDK_NGX_Result_FAIL_OutOfGPUMemory)
            && vkpt_vram_drop_headroom())
            return;
        DLSSFeatureFailed();
        return;
    }

    //qvk.images[]
    int frame_idx = qvk.frame_counter & 1;
    bool denoiseMode = DLSSModeDenoise() == 1;
    NVSDK_NGX_Coordinates sourceOffset = { 0, 0 };
    NVSDK_NGX_Dimensions  sourceSize = {
        resObject.inputWidth,
        resObject.inputHeight,
    };

    NVSDK_NGX_Dimensions targetSize = {
        resObject.outputWidth,
        resObject.outputHeight,
    };

    // what the render-resolution inputs are made at (get_taa_image_extent): the
    // frame's extent is a sub-rectangle of them, from the corner
    NVSDK_NGX_Dimensions imageSize = {
        qvk.extent_taa_images.width,
        qvk.extent_taa_images.height,
    };

    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_TAA_OUTPUT]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_OUTPUT]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_PT_DLSS_MOTION]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_DEPTH]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_PT_MOTION]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_PT_REFLECT_MOTION]);
    // the image actually handed to RR as pInMotionVectorsReflections (the one above is its source)
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_REFLECT_MOTION]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_ALBEDO]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_ROUGHNESS]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_NORMAL]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_SPECULAR_ALBEDO]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_BEFORE_TRANSPARENT]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_RAYLENGTH_DIFFUSE]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_RAYLENGTH_SPECULAR]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_REFLECTED_ALBEDO]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_RESPONSIVITY]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_PARTICLE_LAYER]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_PARTICLE_MOTION]);

    BUFFER_BARRIER(cmd,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR,
        .buffer = qvk.buf_world.buffer,
        .offset = 0,
        .size = VK_WHOLE_SIZE,
        );

    DLSSEvaluation ev;
    DLSSDescribeEvaluation(jitterOffset, &ev);

    // TAA_OUTPUT (pt_dlss_debug's view is blitted raw, not fed to DLSS - DLSSDebugImage)
    NVSDK_NGX_Resource_VK unresolvedColorResource = ToNGXResource(qvk.images[ev.color_image], qvk.images_views[ev.color_image], imageSize, DLSSImageFormat(ev.color_image), false);
    NVSDK_NGX_Resource_VK motionVectorsResource = ToNGXResource(qvk.images[VKPT_IMG_PT_DLSS_MOTION], qvk.images_views[VKPT_IMG_PT_DLSS_MOTION], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);
    NVSDK_NGX_Resource_VK resolvedColorResource = ToNGXResource(qvk.images[VKPT_IMG_DLSS_OUTPUT], qvk.images_views[VKPT_IMG_DLSS_OUTPUT], targetSize, VK_FORMAT_R16G16B16A16_SFLOAT, true);    
    NVSDK_NGX_Resource_VK depthResource = ToNGXResource(qvk.images[VKPT_IMG_DLSS_DEPTH], qvk.images_views[VKPT_IMG_DLSS_DEPTH], imageSize, VK_FORMAT_R32_SFLOAT, false);
    NVSDK_NGX_Resource_VK reflectMotion = ToNGXResource(qvk.images[VKPT_IMG_DLSS_REFLECT_MOTION], qvk.images_views[VKPT_IMG_DLSS_REFLECT_MOTION], imageSize, VK_FORMAT_R32G32_SFLOAT, false);
    NVSDK_NGX_Resource_VK albedo = ToNGXResource(qvk.images[VKPT_IMG_DLSS_ALBEDO], qvk.images_views[VKPT_IMG_DLSS_ALBEDO], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);
    NVSDK_NGX_Resource_VK roughness = ToNGXResource(qvk.images[VKPT_IMG_DLSS_ROUGHNESS], qvk.images_views[VKPT_IMG_DLSS_ROUGHNESS], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);
    NVSDK_NGX_Resource_VK normal = ToNGXResource(qvk.images[VKPT_IMG_DLSS_NORMAL], qvk.images_views[VKPT_IMG_DLSS_NORMAL], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);
    NVSDK_NGX_Resource_VK specularAlbedo = ToNGXResource(qvk.images[VKPT_IMG_DLSS_SPECULAR_ALBEDO], qvk.images_views[VKPT_IMG_DLSS_SPECULAR_ALBEDO], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);
    NVSDK_NGX_Resource_VK beforeTransparent = ToNGXResource(qvk.images[VKPT_IMG_DLSS_BEFORE_TRANSPARENT], qvk.images_views[VKPT_IMG_DLSS_BEFORE_TRANSPARENT], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);
    NVSDK_NGX_Resource_VK diffuseLength = ToNGXResource(qvk.images[VKPT_IMG_DLSS_RAYLENGTH_DIFFUSE], qvk.images_views[VKPT_IMG_DLSS_RAYLENGTH_DIFFUSE], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);
    NVSDK_NGX_Resource_VK specularLength = ToNGXResource(qvk.images[VKPT_IMG_DLSS_RAYLENGTH_SPECULAR], qvk.images_views[VKPT_IMG_DLSS_RAYLENGTH_SPECULAR], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);
    NVSDK_NGX_Resource_VK responsivity = ToNGXResource(qvk.images[VKPT_IMG_DLSS_RESPONSIVITY], qvk.images_views[VKPT_IMG_DLSS_RESPONSIVITY], imageSize, VK_FORMAT_R16_SFLOAT, false);
    NVSDK_NGX_Resource_VK particleLayer = ToNGXResource(qvk.images[VKPT_IMG_DLSS_PARTICLE_LAYER], qvk.images_views[VKPT_IMG_DLSS_PARTICLE_LAYER], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);
    NVSDK_NGX_Resource_VK particleMotion = ToNGXResource(qvk.images[VKPT_IMG_DLSS_PARTICLE_MOTION], qvk.images_views[VKPT_IMG_DLSS_PARTICLE_MOTION], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);

    NVSDK_NGX_VK_GBuffer inBuffer = {
        .pInAttrib[NVSDK_NGX_GBUFFER_ALBEDO] = &albedo        
    };

    NVSDK_NGX_Resource_VK reflectedAlbedo = ToNGXResource(qvk.images[VKPT_IMG_DLSS_REFLECTED_ALBEDO], qvk.images_views[VKPT_IMG_DLSS_REFLECTED_ALBEDO], imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);

    if (!denoiseMode) {
        NVSDK_NGX_VK_DLSS_Eval_Params evalParams = {
            .Feature = {.pInColor = &unresolvedColorResource, .pInOutput = &resolvedColorResource },
            .pInDepth = &depthResource,
            .pInMotionVectors = &motionVectorsResource,
            .InJitterOffsetX = ev.jitter_x,
            .InJitterOffsetY = ev.jitter_y,
            .InRenderSubrectDimensions = sourceSize,
            .InReset = resetAccum ? 1 : 0,
            .InMVScaleX = sourceSize.Width,
            .InMVScaleY = sourceSize.Height,
            .InColorSubrectBase = sourceOffset,
            .InDepthSubrectBase = sourceOffset,
            .InMVSubrectBase = sourceOffset
        };

        NVSDK_NGX_Result res = NGX_VULKAN_EVALUATE_DLSS_EXT(cmd, dlssObj.pDlssFeature, dlssObj.pParams, &evalParams);
        if (NVSDK_NGX_FAILED(res))
        {
            Com_EPrintf("DLSS: NGX_VULKAN_EVALUATE_DLSS_EXT fail: %d", (int)res);
        }
    }
    else {

        NVSDK_NGX_VK_DLSSD_Eval_Params evalParams = {
			.pInColor = &unresolvedColorResource,
			.pInOutput = &resolvedColorResource,
            .pInDepth = &depthResource,
            .pInMotionVectors = &motionVectorsResource,
            .InJitterOffsetX = ev.jitter_x,
            .InJitterOffsetY = ev.jitter_y,
            .InRenderSubrectDimensions = sourceSize,
            .InReset = resetAccum ? 1 : 0,
            .InMVScaleX = sourceSize.Width,
            .InMVScaleY = sourceSize.Height,
            .InColorSubrectBase = sourceOffset,
            .InDepthSubrectBase = sourceOffset,
            .InMVSubrectBase = sourceOffset,
            .pInMotionVectorsReflections = ev.reflection_motion ? &reflectMotion : NULL,
            .pInWorldToViewMatrix = ev.matrices ? ev.world_to_view : NULL,
            .pInViewToClipMatrix = ev.matrices ? ev.view_to_clip : NULL,
			.pInNormals = &normal,
			.pInDiffuseHitDistance = ev.diffuse_hit_distance ? &diffuseLength : NULL,
			.pInSpecularHitDistance = &specularLength,
			.pInSpecularAlbedo = &specularAlbedo,
			.pInDiffuseAlbedo = &albedo,
            .pInRoughness = &roughness,
            .pInReflectedAlbedo = ev.reflected_albedo ? &reflectedAlbedo : NULL,
            .InReflectedAlbedoSubrectBase = sourceOffset,
            .pInColorBeforeTransparency = ev.before_transparency ? &beforeTransparent : NULL,
            .InColorBeforeTransparencySubrectBase = sourceOffset,
            // pt_dlss_particle_layer - see DLSSDescribeEvaluation
            .pInTransparencyLayer = ev.particle_layer ? &particleLayer : NULL,
            .InTransparencyLayerSubrectBase = sourceOffset,
            .pInTransparencyLayerMvecs = ev.particle_motion ? &particleMotion : NULL,
            .InTransparencyLayerMvecsSubrectBase = sourceOffset
        };

		// the responsivity mask (pt_dlss_animated_responsive) - see DLSSDescribeEvaluation; the helper above predates it
		NVSDK_NGX_Parameter_SetVoidPointer(dlssObj.pParams, "DLSSD.ResponsivityMask", ev.responsivity_mask ? &responsivity : NULL);
		NVSDK_NGX_Parameter_SetUI(dlssObj.pParams, "DLSSD.ResponsivityMask.Subrect.Base.X", sourceOffset.X);
		NVSDK_NGX_Parameter_SetUI(dlssObj.pParams, "DLSSD.ResponsivityMask.Subrect.Base.Y", sourceOffset.Y);

		NVSDK_NGX_Result res = NGX_VULKAN_EVALUATE_DLSSD_EXT(cmd, dlssObj.pDlssFeature, dlssObj.pParams, &evalParams);
		// Was never looked at: a failed evaluate just left last frame's output on screen.
		static bool reported_eval_failure = false;
		if (NVSDK_NGX_FAILED(res) && !reported_eval_failure)
		{
			Com_WPrintf("DLSS-RR evaluate failed: 0x%08x (reported once)\n", (unsigned)res);
			reported_eval_failure = true;
		}
    } 
   
}

char* GetDLSSVulkanInstanceExtensions()
{
    uint32_t     instanceExtCount;
    const char** ppInstanceExts;
    uint32_t     deviceExtCount;
    const char** ppDeviceExts;

    NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_RequiredExtensions(
        &instanceExtCount, &ppInstanceExts, &deviceExtCount, &ppDeviceExts);
    if (!NVSDK_NGX_SUCCEED(r))
    {
        Com_Error(ERR_FATAL, "No ray tracing capable GPU found.");
    }

    char* v = GetEmptyString(256);
    char* vStart = v;

    for (uint32_t i = 0; i < instanceExtCount; i++)
    {
        int stringLength = strlen(ppDeviceExts[i]);

        memcpy(v, ppDeviceExts[i], stringLength);
        v += stringLength;
        *v = ';';
        v++;
    }

    return vStart;
}

char* GetDLSSVulkanDeviceExtensions()
{
    uint32_t     instanceExtCount;
    const char** ppInstanceExts;
    uint32_t     deviceExtCount;
    const char** ppDeviceExts;

    NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_RequiredExtensions(
        &instanceExtCount, &ppInstanceExts, &deviceExtCount, &ppDeviceExts);
    if (!NVSDK_NGX_SUCCEED(r))
    {
        Com_Error(ERR_FATAL, "No ray tracing capable GPU found.");
    }

    char* v = GetEmptyString(256);
    char* vStart = v;


    for (uint32_t i = 0; i < deviceExtCount; i++)
    {
        if (strcmp(ppDeviceExts[i], VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) == 0)
        {
            continue;
        }
        int stringLength = strlen(ppDeviceExts[i]);

        memcpy(v, ppDeviceExts[i], stringLength);
        v += stringLength;
        *v = ';';
        v++;
    }

    return vStart;
}

#ifndef _WIN32
/* The directory the binary is in, where NGX looks for its feature libraries. */
char* GetFolderPath()
{
    char*   outFolderPath = GetEmptyString(MAX_OSPATH);
    ssize_t len = readlink("/proc/self/exe", outFolderPath, MAX_OSPATH - 1);
    char*   slash;

    if (len <= 0) {
        strcpy(outFolderPath, ".");
        return outFolderPath;
    }

    outFolderPath[len] = 0;
    if ((slash = strrchr(outFolderPath, '/')))
        *slash = 0;

    return outFolderPath;
}
#else
char* GetFolderPath()
{
    wchar_t appPath[MAX_OSPATH];
    GetModuleFileNameW(NULL, appPath, MAX_OSPATH);

    char* curFolderPath = (char*)&appPath;
    char* outFolderPath = GetEmptyString(MAX_OSPATH);
    int index = 0;
    int lastIndex = 0;

    while (curFolderPath && *curFolderPath != '\0') {
        if (*curFolderPath == '\\') {
            lastIndex = index;
        }
        curFolderPath += 2;
        index++;
    }

    wcstombs(outFolderPath, &appPath, lastIndex);

    return outFolderPath;
}
#endif

/* pt_dlss's choice without the renderer restart: the render scale it implies, and a
   retry for a feature that failed. The D3D12 renderer's pt_dlss callback - it remakes
   its images at the new size the next frame, and a vid_rtx 0/1 would leave it for
   Vulkan. */
void DLSSModeSelected(cvar_t* self) {

    /* pt_dlss on with RR selected turns RR on, and off turns it off (see
       DlssRayReconstructionSelected). From InitDLSSCvars oldCvarValue is this value
       already, so start-up is no edge. */
    if (cvar_pt_dlss_dldn)
        DlssRayReconstructionSelected(RRSelectedBy(oldCvarValue, cvar_pt_dlss_dldn->integer),
                                      RRSelectedBy(self->integer, cvar_pt_dlss_dldn->integer));

    recreateSwapChain = qtrue;

    /* The user picked a mode, so retry creation even if a previous attempt gave up. */
    dlssRuntimeFailed = qfalse;

    switch (self->integer) {
    case -1:
        Cvar_SetInteger(scr_viewsize, 25, FROM_MENU);
        break;
    case 1:
        Cvar_SetInteger(scr_viewsize, 50, FROM_MENU);
        break;
    case 2:
        Cvar_SetInteger(scr_viewsize, 59, FROM_MENU);
        break;
    case 3:
        Cvar_SetInteger(scr_viewsize, 66, FROM_MENU);   
        break;
    case 4:
    case 0:
    case 5:
        Cvar_SetInteger(scr_viewsize, 100, FROM_MENU);
        break;
    }

    oldCvarValue = self->integer;
}

void viewsize_changed(cvar_t* self) {
    DLSSModeSelected(self);
    Cvar_SetByVar(vid_rtx, "0", FROM_MENU);
    Cvar_SetByVar(vid_rtx, "1", FROM_MENU);
}

/*
================================================================================
DLSS RAY RECONSTRUCTION SWITCHES TAA AND THE SVGF DENOISER OFF

RR is a denoiser AND a temporal upscaler, so running the old pair underneath it
means denoising twice and resolving temporally twice. The RR integration guide is
explicit that it wants the raw noisy signal - A-SVGF's temporal accumulation
violates the independent-sample assumption RR is built on - and TAA on top of
RR's own temporal resolve just adds lag and smearing.

THE CONTRACT (Matt, 12-13: "when people turn on ray reconstruction TAA and the
denoiser should go off. If they want to turn them on after for whatever reason
they should be able to"):

  RR selected     flt_taa and flt_enable are SET to 0, so the menu shows them off.
                  What they were is held in pt_dlss_dldn_prev_taa / _denoiser.
  turned back on  obeyed under RR: flt_enable 1 runs A-SVGF under it
                  (DLSSBypassDenoiser false - pt_dlss_bypass_denoiser 0's path),
                  flt_taa 1 or 2 runs TAA at render resolution under it
                  (evaluate_taa_settings; DLSS does the upscaling). TAA is the last
                  stage of A-SVGF, so as without DLSS it needs the denoiser on.
  RR off          each is given back from the held value, unless the player set it
                  since (it is no longer 0); the held values are cleared. A held 0
                  gives back the DEFAULT (flt_enable 1, flt_taa 2): see RestoreValue.

"Selected" is pt_dlss != 0 AND pt_dlss_dldn != 0 AND RR's DLL usable - taken from
the player's changes only (both cvars' callbacks), so loading a config never
counts, and pt_dlss 0 is an "RR off" like pt_dlss_dldn 0.

WHY THE HELD VALUES ARE CVARS. An earlier build wrote the pair and restored it from
file-scope ints, only on the pt_dlss_dldn ON->OFF edge: pt_dlss 0 left the player
with no DLSS, no denoiser and no anti-aliasing - raw 1-spp - and a restart lost the
ints for good. It was then taken out, and RR overrode the pair per frame instead,
which left the menu showing them on and made turning them back on do nothing.
Archived cvars survive the restart, and pt_dlss's callback closes the other door.

OLDER CONFIGS. A config that has RR on and holds nothing comes from those builds,
whose flt_taa / flt_enable (often still the defaults, 2 and 1) were ignored under RR
and are now obeyed. DlssRayReconstructionUpgrade switches them off once, as turning
RR on does, once NGX says RR runs here - so the picture does not change.
================================================================================
*/
static qboolean RRSelectedBy(int dlss, int dldn)
{
    return (dlss != 0 && dldn != 0 && dlssRRAvailable) ? qtrue : qfalse;
}

// a value held for the RR-off restore: what it was, or (upgrade only) the default
// where that was already 0, so turning RR off never leaves raw 1-spp
static int HeldValue(const cvar_t* var, qboolean upgrade)
{
    if (var->integer != 0 || !upgrade)
        return var->integer;
    return atoi(var->default_string);
}

/* What RR off gives back from a held value: nothing for -1 (none held), the held
   value itself when it is on, and the cvar's DEFAULT for a held 0. A 0 is held when
   the pair was already off as RR went on - Matt's own config held 0/0 (12-21), so
   turning RR off left no denoiser and no anti-aliasing: raw 1-spp, which he took
   for the old denoiser being "a lot more noisy than stock". Without RR, nobody
   turning it off is asking for raw samples; the menu still turns either off. */
static int RestoreValue(const cvar_t* var, int held)
{
    if (held < 0)
        return -1;
    if (held == 0)
        return atoi(var->default_string);
    return held;
}

static void DlssRayReconstructionSelected(qboolean was, qboolean now)
{
    cvar_t* taa = Cvar_FindVar("flt_taa");
    cvar_t* denoiser = Cvar_FindVar("flt_enable");

    if (was == now || !taa || !denoiser)
        return;

    if (now) {
        Cvar_SetInteger(cvar_pt_dlss_dldn_prev_taa, HeldValue(taa, qfalse), FROM_CODE);
        Cvar_SetInteger(cvar_pt_dlss_dldn_prev_denoiser, HeldValue(denoiser, qfalse), FROM_CODE);
        // FROM_MENU: the player's own change, archived, with the cvars' callbacks
        Cvar_SetInteger(taa, 0, FROM_MENU);
        Cvar_SetInteger(denoiser, 0, FROM_MENU);
        Com_Printf("DLSS Ray Reconstruction on: anti-aliasing (flt_taa) and the denoiser "
                   "(flt_enable) switched off - RR does both. Turn either back on to run it "
                   "under RR; turning RR off gives them back.\n");
        return;
    }

    const int heldTaa = RestoreValue(taa, cvar_pt_dlss_dldn_prev_taa->integer);
    const int heldDenoiser = RestoreValue(denoiser, cvar_pt_dlss_dldn_prev_denoiser->integer);
    if (heldTaa > 0 && taa->integer == 0)
        Cvar_SetInteger(taa, heldTaa, FROM_MENU);
    if (heldDenoiser > 0 && denoiser->integer == 0)
        Cvar_SetInteger(denoiser, heldDenoiser, FROM_MENU);
    Cvar_SetInteger(cvar_pt_dlss_dldn_prev_taa, -1, FROM_CODE);
    Cvar_SetInteger(cvar_pt_dlss_dldn_prev_denoiser, -1, FROM_CODE);
    if (heldTaa > 0 || heldDenoiser > 0)
        Com_Printf("DLSS Ray Reconstruction off: anti-aliasing (flt_taa %d) and the denoiser "
                   "(flt_enable %d) are back.\n", taa->integer, denoiser->integer);
}

/* See OLDER CONFIGS above. Once per process, from DLSSPublishAvailability once NGX is
   up and has said whether RR runs here (dlssRRAvailable), so a config whose RR cannot
   run keeps its denoiser. FROM_CODE: no callbacks at start-up; archived as a menu set
   would be, or a default left out of the config would come back next launch. */
static void DlssRayReconstructionUpgrade(void)
{
    static qboolean done;
    cvar_t* taa = Cvar_FindVar("flt_taa");
    cvar_t* denoiser = Cvar_FindVar("flt_enable");

    if (done || !dlssObj.isInitalized || !dlssObj.pParams || !taa || !denoiser
        || !cvar_pt_dlss_dldn_prev_taa || !cvar_pt_dlss_dldn_prev_denoiser)
        return;
    done = qtrue;

    if (!RRSelectedBy(cvar_pt_dlss->integer, cvar_pt_dlss_dldn->integer)
        || cvar_pt_dlss_dldn_prev_taa->integer != -1 || cvar_pt_dlss_dldn_prev_denoiser->integer != -1)
        return;

    Cvar_SetInteger(cvar_pt_dlss_dldn_prev_taa, HeldValue(taa, qtrue), FROM_CODE);
    Cvar_SetInteger(cvar_pt_dlss_dldn_prev_denoiser, HeldValue(denoiser, qtrue), FROM_CODE);
    if (taa->integer != 0 || denoiser->integer != 0)
        Com_Printf("DLSS Ray Reconstruction is on: anti-aliasing (flt_taa %d) and the denoiser "
                   "(flt_enable %d) switched off, as turning RR on now does. Turning RR off "
                   "gives them back.\n", taa->integer, denoiser->integer);
    Cvar_SetInteger(taa, 0, FROM_CODE);
    Cvar_SetInteger(denoiser, 0, FROM_CODE);
    taa->flags |= CVAR_ARCHIVE;
    denoiser->flags |= CVAR_ARCHIVE;
}

void DlssModeChanged(cvar_t* self) {
    recreateSwapChain = qtrue;
    dlssModeChanged = qtrue;

    // Before the scr_viewsize switch below, which returns early in most cases.
    DlssRayReconstructionSelected(RRSelectedBy(cvar_pt_dlss->integer, dldn_prev),
                                  RRSelectedBy(cvar_pt_dlss->integer, self->integer));
    dldn_prev = self->integer;

    switch (cvar_pt_dlss->integer) {
    case -1:
        Cvar_SetInteger(scr_viewsize, 25, FROM_MENU);
        return;
    case 1:
        Cvar_SetInteger(scr_viewsize, 50, FROM_MENU);
        return;
    case 2:
        Cvar_SetInteger(scr_viewsize, 59, FROM_MENU);
        return;
    case 3:
        Cvar_SetInteger(scr_viewsize, 66, FROM_MENU);
        return;
    case 4:
    case 5:
    case 0:
        Cvar_SetInteger(scr_viewsize, 100, FROM_MENU);
        return;
    }
}

qboolean DLSSChanged() {
    return recreateSwapChain;
}

void DLSSSwapChainRecreated() {
    recreateSwapChain = qfalse;
}

void DLSSPrintCallback(const char* message, NVSDK_NGX_Logging_Level loggingLevel, NVSDK_NGX_Feature sourceComponent) {
    Com_EPrintf(message);
}

const wchar_t* GetWC(const char* c)
{
    const size_t cSize = strlen(c) + 1;
    wchar_t* wc = malloc(sizeof(wchar_t) * cSize);
    mbstowcs(wc, c, cSize);

    return wc;
}

/* ------------------------------------------------------------------ */
/* DLSS Frame Generation (DLSS-G)                                       */
/*                                                                      */
/* Prototype: creates and evaluates the feature and writes the          */
/* interpolated frame into VKPT_IMG_DLSS_FG_OUTPUT. It does NOT yet     */
/* pace or present that frame - `pt_dlss_fg_show 1` simply blits the    */
/* interpolated image instead of the real one so the output can be      */
/* judged by eye. Real frame generation needs a second, timed present;  */
/* see the notes in R_EndFrame_RTX.                                     */
/* ------------------------------------------------------------------ */

static NVSDK_NGX_Handle* dlssgFeature = NULL;
static uint32_t dlssgWidth = 0;
static uint32_t dlssgHeight = 0;
/* The RENDER extent the feature was created for - the largest it may be fed. Tracked
   separately from the output extent because changing the DLSS mode (Quality -> DLAA,
   say) changes the render resolution while the output resolution stays put. Since
   11-06 the feature is made with DynamicResolutionScaling for DLSSFeatureResolution's
   extent, and a frame within it is fed as a subrect; a frame LARGER than it remakes
   it (fed past its promise, NGX faults). */
static uint32_t dlssgRenderWidth = 0;
static uint32_t dlssgRenderHeight = 0;
/* Generated frames per real frame the feature was CREATED for (1 = 2x, 3 = 4x). Held
   with the extents because it is a create-time property, not just an Evaluate input -
   see DLSSG_CreateFeature. Must be reset with them, or a stale value lets a 2x feature
   survive a switch to 4x. */
static uint32_t dlssgMultiFrameCount = 0;
/* One hard failure is enough - without this a failing create is retried every
   frame, which spams the log and stalls on vkDeviceWaitIdle each time. */
static qboolean dlssgFailed = qfalse;

static cvar_t* cvar_pt_dlss_fg = NULL;
static cvar_t* cvar_pt_dlss_fg_show = NULL;
/* Multiplier applied to VKPT_IMG_PT_DLSS_MOTION before DLSS-G reads it.
   0 (the default) means "use the render extent", which is what the Super Resolution
   path does - see the note where it is used. Any other value is used literally, so the
   old behaviour is `pt_dlss_fg_mvscale 1`. */
static cvar_t* cvar_pt_dlss_fg_mvscale = NULL;

void InitDLSSGCvars()
{
    /* 0 = off. Otherwise the MULTIPLIER: 2 = 2x (one generated frame), up to
       6 = 6x on hardware that allows it. 1 is accepted as a synonym for 2 so the
       original on/off meaning of this cvar keeps working. */
    cvar_pt_dlss_fg = Cvar_Get("pt_dlss_fg", "0", CVAR_ARCHIVE);

    /* Debug view: blit the INTERPOLATED frame to the swapchain instead of the real
       one. This is not frame generation - it shows what the interpolator produces so
       its quality can be judged before the present-pacing work is done. Expect the
       image to sit roughly half a frame behind the real one. */
    cvar_pt_dlss_fg_show = Cvar_Get("pt_dlss_fg_show", "0", 0);

    cvar_pt_dlss_fg_mvscale = Cvar_Get("pt_dlss_fg_mvscale", "0", CVAR_ARCHIVE);

    /* The lowest RENDER rate a multiplier is allowed to leave. The render rate is
       what the game samples input at, and it is pinned at refresh / multiplier -
       see DLSSGDisplayMaxMultiplier(). Registered here so it exists before any
       frame with FG active has run, otherwise typing it in the console gets
       "unknown command". 0 disables the cap. */
    Cvar_Get("pt_dlss_fg_min_base", "30", CVAR_ARCHIVE);

    /* Depth-space controls. pt_dlss_fg_depthmode 0 restores the old shared linear
       depth buffer, which is the A/B for the glass-artifact fix; the other three are
       DLSS-G's own depth heuristics, in Quake world units once depthmode is 1. */
    Cvar_Get("pt_dlss_fg_depthmode", "1", 0);
    Cvar_Get("pt_dlss_fg_depth_scale", "1.0", 0);
    Cvar_Get("pt_dlss_fg_depth_partition", "600.0", 0);
    Cvar_Get("pt_dlss_fg_depth_separation", "40.0", 0);
    Cvar_Get("pt_dlss_fg_mvinvalid", "0", 0);
    Cvar_Get("pt_dlss_fg_cambasis", "1", 0);
    Cvar_Get("pt_dlss_fg_camfwd_sign", "0", 0);   /* 0 = resolve automatically */
    Cvar_Get("pt_dlss_fg_mat_transpose", "0", 0);
    Cvar_Get("pt_dlss_fg_mat_yflip", "0", 0);
    Cvar_Get("pt_dlss_fg_proj", "1", 0);
    /* HUD-less hint - see the comment at .pHudless in DLSSGApply. 0 = do not provide it. */
    Cvar_Get("pt_dlss_fg_hudless", "1", 0);
}

unsigned int DLSSGMaxMultiplier()
{
    /* dlssgMaxGeneratedFrames is what the driver reported; the images only exist for
       DLSSG_MAX_GENERATED_FRAMES of them. */
    unsigned int generated = dlssgMaxGeneratedFrames;
    if (generated > DLSSG_MAX_GENERATED_FRAMES)
        generated = DLSSG_MAX_GENERATED_FRAMES;
    if (generated < 1)
        generated = 1;
    return generated + 1;
}

/* THE DISPLAY, NOT THE DRIVER, SETS THE USEFUL MULTIPLIER.

   The present schedule spaces every rendered frame's group over `multiplier` refresh
   intervals (main.c: slot = the vblank period, group = slot * total), so the presented
   rate saturates at the refresh rate and the RENDER rate is pinned at refresh /
   multiplier. Reflex_FGRenderRateCap() says the same thing from the other side. The game
   samples input once per RENDERED frame, so on a fixed 60 Hz panel:

     2x -> 30 rendered / 60 presented   - 30 Hz input, and the display is already full
     4x -> 15 rendered / 60 presented   - 15 Hz input, SAME 60 on screen
     6x -> 10 rendered / 60 presented   - 10 Hz input, SAME 60 on screen

   Above 2x there is no headroom left to sell: every extra generated frame is paid for by
   dividing the input rate, and DLSS-G has to bridge a wider gap from a slower base, so
   the interpolation gets worse too. Matt measured exactly this - "above 2x the input
   framerate goes down and the smoothness gets worse". MFG 3x-6x is for 120/144/240 Hz
   panels, where the extra presents have somewhere to go.

   So cap the multiplier at refresh / pt_dlss_fg_min_base. 60 Hz -> 2x, 120 Hz -> 4x,
   144 Hz -> 4x, 240 Hz -> 6x (the driver max). pt_dlss_fg_min_base 0 disables the cap for
   anyone who wants to see it for themselves.

   THE REFRESH READING IS LATCHED, and that is not fussiness. DLSSGMultiplier() feeds
   desired_swapchain_images() and the per-frame swapchain-recreate check, so a multiplier
   that flickers between two values recreates the swapchain every single frame. A reading
   of 0 (no window yet, display index lost) must therefore never lower the cap - keep the
   last valid one. */
static unsigned int DLSSGDisplayMaxMultiplier(void)
{
    static cvar_t *cvar_min_base = NULL;
    static int cached_refresh_hz = 0;   /* last VALID reading; never cleared */

    if (cvar_min_base == NULL)
        cvar_min_base = Cvar_Get("pt_dlss_fg_min_base", "30", CVAR_ARCHIVE);

    /* THIS CAP IS A FIFO ARGUMENT AND ONLY APPLIES WITH VSYNC ON.

       Everything in the comment above is true only because VBLANK makes the presented
       rate saturate at the refresh rate; only then is an extra generated frame paid for
       by dividing the render rate. With vsync OFF the present mode is IMMEDIATE, nothing
       saturates, and 4x on a 30 fps base genuinely presents 120/s WITH TEARING - which is
       what the player asked for when they turned vsync off. Applied unconditionally this
       silently rewrites a requested 3x or 4x to 2x under exactly the conditions where its
       premise does not hold, and the symptom is "frame generation does nothing and the
       screen never tears".

       READ THE CVARS, NOT qvk.present_mode. This function feeds DLSSGMultiplier(), which
       feeds desired_swapchain_images(), so reading back a value that the swapchain create
       produced would make the image count depend on its own result.

       And do NOT call fg_wants_no_vsync() to test the override: it asks
       DLSSGMultiplier() > 1, which calls this function, so it recurses forever. */
    {
        cvar_t *vsync = Cvar_WeakGet("vid_vsync");
        cvar_t *force_novsync = Cvar_WeakGet("pt_dlss_fg_force_novsync");
        bool vsync_on = vsync && vsync->integer != 0
            && !(force_novsync && force_novsync->integer != 0);
        if (!vsync_on)
            return 0;           /* no cap - the presented rate really is base x multiplier */
    }

    if (cvar_min_base->integer <= 0)
        return 0;               /* cap disabled */

    int refresh_hz = Reflex_DisplayRefreshHz();
    if (refresh_hz > 0)
        cached_refresh_hz = refresh_hz;
    if (cached_refresh_hz <= 0)
        return 0;               /* nothing known yet - do not cap on a guess */

    unsigned int allowed = (unsigned int)(cached_refresh_hz / cvar_min_base->integer);
    if (allowed < 2)
        allowed = 2;            /* 2x is always on the table */
    return allowed;
}

unsigned int DLSSGMultiplier()
{
    if (!DLSSGEnabled())
        return 0;

    int requested = cvar_pt_dlss_fg->integer;
    if (requested <= 1)
        requested = 2;          /* 1 kept as a synonym for 2x */

    /* THE DRIVER CAP USED TO BE SILENT, and it produces a symptom identical to the
       display cap: "I picked 4x and it runs 2x". DLSSGMaxMultiplier() clamps to
       dlssgMaxGeneratedFrames + 1, which falls back to 1 (so 2x) whenever the NGX
       MultiFrameCountMax query fails - on a perfectly capable card. With it printing
       nothing there were three indistinguishable causes (display cap, driver cap,
       swapchain acquire shortfall) and the log could not tell them apart. Announce it
       once per requested value, the same way the display clamp does. */
    unsigned int maxMult = DLSSGMaxMultiplier();
    if ((unsigned int)requested > maxMult) {
        static int driver_announced_for = 0;
        if (driver_announced_for != cvar_pt_dlss_fg->integer) {
            driver_announced_for = cvar_pt_dlss_fg->integer;
            Com_Printf("DLSS-G: %dx requested but the driver reports a maximum of %ux "
                "(MultiFrameCountMax). Running %ux.\n",
                cvar_pt_dlss_fg->integer, maxMult, maxMult);
        }
        requested = (int)maxMult;
    }

    unsigned int displayMax = DLSSGDisplayMaxMultiplier();
    if (displayMax > 0 && (unsigned int)requested > displayMax) {
        static int announced_for = 0;
        if (announced_for != cvar_pt_dlss_fg->integer) {
            announced_for = cvar_pt_dlss_fg->integer;
            Com_Printf("DLSS-G: %dx requested but this display can only show %u distinct "
                "frames per rendered frame, so %ux is the most it can use. Above that the "
                "presented rate is unchanged and only the render rate - and with it the "
                "input rate - goes down. Running %ux. Set pt_dlss_fg_min_base 0 to "
                "override.\n",
                cvar_pt_dlss_fg->integer, displayMax, displayMax, displayMax);
        }
        requested = (int)displayMax;
    }

    return (unsigned int)requested;
}

static unsigned int dlssgFrameBudget = 0;   /* 0 = no limit */

void DLSSGSetFrameBudget(unsigned int maxGeneratedFrames)
{
    dlssgFrameBudget = maxGeneratedFrames;
}

unsigned int DLSSGGeneratedFrames()
{
    unsigned int mult = DLSSGMultiplier();
    unsigned int generated = mult ? mult - 1 : 0;

    /* Generating frames the display cannot show is worse than not generating them: each
       one costs an Evaluate and a present, and the display then samples the group at
       whatever phase it happens to be in. See the budget note in main.c. */
    if (dlssgFrameBudget && generated > dlssgFrameBudget)
        generated = dlssgFrameBudget;

    return generated;
}

qboolean DLSSGEnabled()
{
    if (dlssgFailed || cvar_pt_dlss_fg == NULL || !dlssFGAvailable)
        return qfalse;

    /* The backbuffer we hand DLSS-G is VKPT_IMG_DLSS_OUTPUT, so frame generation only
       makes sense while DLSS itself is producing that image. */
    return DLSSEnabled() && cvar_pt_dlss_fg->integer != 0;
}

qboolean DLSSGFeatureReady()
{
    return dlssgFeature != NULL ? qtrue : qfalse;
}

/* A renderer whose feature create or evaluate failed (the D3D12 one; the Vulkan path
   sets it itself): DLSSGEnabled() is false from then on, as after a failure here. */
void DLSSGFeatureFailed(void)
{
    dlssgFailed = qtrue;
}

qboolean DLSSGShowInterpolated()
{
    return dlssgFeature != NULL
        && cvar_pt_dlss_fg_show != NULL
        && cvar_pt_dlss_fg_show->integer != 0;
}

/* Output image for generated frame `generatedIndex` (1-based). One image per generated
   frame, because they all have to stay live until each has been presented. (The D3D12
   renderer's evaluations write the same images.) */
int DLSSGOutputImageIndex(unsigned int generatedIndex)
{
    switch (generatedIndex) {
    case 2:  return VKPT_IMG_DLSS_FG_OUTPUT2;
    case 3:  return VKPT_IMG_DLSS_FG_OUTPUT3;
    case 4:  return VKPT_IMG_DLSS_FG_OUTPUT4;
    case 5:  return VKPT_IMG_DLSS_FG_OUTPUT5;
    default: return VKPT_IMG_DLSS_FG_OUTPUT;
    }
}

VkImage GetDLSSGImage(unsigned int generatedIndex)
{
    return qvk.images[DLSSGOutputImageIndex(generatedIndex)];
}

void DestroyDLSSGFeature()
{
    dlssgWidth = 0;
    dlssgHeight = 0;
    dlssgRenderWidth = 0;
    dlssgRenderHeight = 0;
    dlssgMultiFrameCount = 0;

    if (dlssgFeature != NULL) {
        vkpt_device_wait_idle();

        NVSDK_NGX_Result res = NVSDK_NGX_VULKAN_ReleaseFeature(dlssgFeature);
        if (NVSDK_NGX_FAILED(res)) {
            Com_EPrintf("DLSS-G: ReleaseFeature failed: 0x%08x\n", (unsigned int)res);
        }
        dlssgFeature = NULL;
    }

    dlssgWidth = 0;
    dlssgHeight = 0;
}

static qboolean ValidateDLSSGFeature(VkCommandBuffer cmd, uint32_t width, uint32_t height,
                                     uint32_t renderWidth, uint32_t renderHeight,
                                     uint32_t multiFrameCount)
{
    if (!dlssObj.isInitalized || dlssObj.pParams == NULL)
        return qfalse;

    /* multiFrameCount joins the extents as a CREATE-TIME property. It is not just a
       per-Evaluate parameter - see the long note in DLSSG_CreateFeature - so changing
       the multiplier has to tear the feature down and build a new one, exactly like a
       resolution change does. Leaving it out of this comparison would keep a 2x feature
       alive after the player selected 4x, which is the state that was measured on
       2026-09-02: three generated frames, all identical, all at the 2x midpoint. */
    /* DYNAMIC RESOLUTION (11-06): a feature whose render extent still covers this
       frame's is kept - a DRS step down, or back up to where it was, remakes nothing.
       A new one is made for the largest extent the frame can have without a settings
       change, Super Resolution's rule (DLSSFeatureResolution). */
    if (dlssgFeature != NULL
        && dlssgWidth == width && dlssgHeight == height
        && dlssgRenderWidth >= renderWidth && dlssgRenderHeight >= renderHeight
        && dlssgMultiFrameCount == multiFrameCount)
        return qtrue;

    if (dlssgFeature != NULL)
        DestroyDLSSGFeature();

    struct DLSSRenderResolution made = { (int)renderWidth, (int)renderHeight, (int)width, (int)height };
    DLSSFeatureResolution(&made);
    renderWidth = (uint32_t)made.inputWidth;
    renderHeight = (uint32_t)made.inputHeight;

    /* The "native backbuffer format" is the format of the colour we hand over, which
       is VKPT_IMG_DLSS_OUTPUT - rgba16f, not the swapchain format, because the
       swapchain image is not written until the final blit. */
    unsigned int res = DLSSG_CreateFeature(cmd, dlssObj.pParams, width, height,
                                           renderWidth, renderHeight,
                                           VK_FORMAT_R16G16B16A16_SFLOAT,
                                           multiFrameCount, &dlssgFeature);

    if (res != (unsigned int)NVSDK_NGX_Result_Success) {
        Com_EPrintf("DLSS-G: feature create failed: 0x%08x - see DLSSTemp/nvngx_dlssg*.log\n", res);
        dlssgFeature = NULL;
        dlssgFailed = qtrue;
        return qfalse;
    }

    dlssgWidth = width;
    dlssgHeight = height;
    dlssgRenderWidth = renderWidth;
    dlssgRenderHeight = renderHeight;
    dlssgMultiFrameCount = multiFrameCount;
    /* The multi-frame count is in this line deliberately: a feature created with 1 when
       the player asked for 4x is the exact failure this was, and it was invisible in the
       log for weeks because the line only mentioned the extents. */
    Com_Printf("DLSS-G: frame generation feature created at %ux%u (render up to %ux%u), "
        "%u generated frame(s) per real frame (%ux)\n",
        width, height, renderWidth, renderHeight, multiFrameCount, multiFrameCount + 1);
    return qtrue;
}

/* Q2RTX stores 4x4 matrices column-major (the translation lives in elements 12..14,
   see the viewport_proj literal in main.c). NGX documents its matrices as
   float[4][4] without stating the order; NVIDIA's own samples feed row-major.
   THIS IS THE FIRST THING TO FLIP if the interpolated frame looks structurally
   wrong while depth and motion vectors are visibly fine. */
static void mat4_transpose(float* dst, const float* src)
{
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            dst[r * 4 + c] = src[c * 4 + r];
        }
    }
}

/* THE API-FREE HALF OF DLSSGApply: every input to an evaluation but the resources,
   for the Vulkan path below and the D3D12 renderer (d3d12/frontend.c), which hand it to
   NGX through the same code (dlssg_ngx.hpp). Run once the feature is valid for this
   frame; multiFrameIndex is the caller's to set for each generated frame. */
void DLSSGDescribeEvaluation(qboolean resetAccum, DLSSGEvaluation* ev)
{
    const uint32_t outWidth = qvk.extent_unscaled.width;
    const uint32_t outHeight = qvk.extent_unscaled.height;

    memset(ev, 0, sizeof(*ev));
    DLSSGEvalDesc* d = &ev->desc;

    QVKUniformBuffer_t* ubo = &vkpt_refdef.uniform_buffer;

    /* clipToPrevClip / prevClipToClip are built from the view-projection pair rather
       than from V/P separately, because the UBO carries V_prev and P_prev but no
       inverse of V_prev. */
    /* A PROJECTION WHOSE DEPTH ROW MATCHES THE DEPTH IMAGE WE HAND OVER - pt_dlss_fg_proj.

       This is the start-of-motion glitch: stand still, tap forward, and near objects
       (the red crystals at the mgu5m1 start are the easiest place to see it) jump in the
       generated frame. DLSS-G rebuilds each pixel's position from (screen xy, depth)
       through clipToCameraView / clipToPrevClip, so the z row of these matrices has to
       produce exactly the value in the depth image.

       It did not. The FG depth image holds 1/z (view-space Z, pt_dlss_linear_z, with
       depthInverted), about 0.01 at 100 units. ubo->P's z row is
       z/w = (f+n)/(f-n) + 2fn/((f-n) z), which with n = 1, f = 4096 only spans
       1.0005 .. 3 and is never used for depth anywhere in the renderer. Inverting it at
       z/w = 0.01 puts every pixel about 2 units BEHIND the camera.

       Why only when you start to move, and only forward: at a standstill clipToPrevClip
       is the identity, so the depth never matters. Rotation does not depend on depth
       either, so turning looked right. Any translation - even a tap of the key - is
       applied to points DLSS-G believes are 2 units away, so the parallax is enormous
       and near, bright objects visibly jump.

       Replacing the z row with z_clip = 1, w = z gives z/w = 1/z, the depth image's own
       value, by construction. x, y and w are untouched, so nothing else moves. Built
       for both frames, since clipToPrevClip goes through the previous projection too.
       0 restores the old matrices for an A/B. */
    mat4_t Pfg, Pfg_prev, invPfg;
    memcpy(Pfg, *ubo->P, sizeof(Pfg));
    memcpy(Pfg_prev, *ubo->P_prev, sizeof(Pfg_prev));
    const qboolean fgProj = Cvar_Get("pt_dlss_fg_proj", "1", 0)->integer ? qtrue : qfalse;
    if (fgProj) {
        /* Column-major: row 2 is elements 2, 6, 10, 14. */
        Pfg[2] = Pfg[6] = Pfg[10] = 0.0f;           Pfg[14] = 1.0f;
        Pfg_prev[2] = Pfg_prev[6] = Pfg_prev[10] = 0.0f; Pfg_prev[14] = 1.0f;
        inverse(Pfg, invPfg);
    } else {
        memcpy(invPfg, *ubo->invP, sizeof(invPfg));
    }

    mat4_t VP, VP_prev, invVP, invVP_prev, clipToPrev, prevToClip;
    mult_matrix_matrix(VP, Pfg, *ubo->V);
    mult_matrix_matrix(VP_prev, Pfg_prev, *ubo->V_prev);
    inverse(VP, invVP);
    inverse(VP_prev, invVP_prev);
    mult_matrix_matrix(clipToPrev, VP_prev, invVP);
    mult_matrix_matrix(prevToClip, VP, invVP_prev);

    /* MATRIX LAYOUT A/B - pt_dlss_fg_mat_transpose / pt_dlss_fg_mat_yflip.

       The FG guide says "float[4][4] in row-major order (assuming post-multiplication)",
       and Streamline, which NVIDIA builds DLSS-G's inputs with, composes its matrices
       left-to-right (clipToPrevClip = clipToView * viewToPrevView * prevViewToClip) and
       stores camera position in row 3. That is the D3D row-vector convention, and a
       row-vector matrix stored row-major is the SAME 16 floats as a column-vector matrix
       stored column-major, which is what Q2RTX has. If that reading is right, the
       transpose below hands DLSS-G the translation in its projective row.

       Invisible at a standstill: the clip-to-prev-clip pair is identity then, and the
       transpose of identity is identity. It only goes wrong once the camera moves,
       which is when the start-of-motion glitch appears. Default 0 (no transpose),
       per the guide; 1 is the original behaviour. Measured with the old projection it
       made no difference, but that projection broke every translation anyway - see
       pt_dlss_fg_proj above - so that measurement says nothing about this.

       yflip conjugates the clip-space matrices by diag(1,-1,1,1). Q2RTX's P negates y
       (Vulkan NDC, +y down) and D3D clip space, which the SDK is written against, has
       +y up. Independent of the transpose question, so both can be swept. */
    float srcViewToClip[16], srcClipToView[16], srcClipToPrev[16], srcPrevToClip[16];
    memcpy(srcViewToClip, Pfg, sizeof(srcViewToClip));
    memcpy(srcClipToView, invPfg, sizeof(srcClipToView));
    memcpy(srcClipToPrev, clipToPrev, sizeof(srcClipToPrev));
    memcpy(srcPrevToClip, prevToClip, sizeof(srcPrevToClip));

    if (Cvar_Get("pt_dlss_fg_mat_yflip", "0", 0)->integer) {
        /* Column-major, element [c * 4 + r]. F*M negates row 1, M*F negates column 1,
           F*M*F negates the entries where exactly one of the two is 1. */
        for (int c = 0; c < 4; c++) {
            for (int r = 0; r < 4; r++) {
                const int i = c * 4 + r;
                if (r == 1) srcViewToClip[i] = -srcViewToClip[i];
                if (c == 1) srcClipToView[i] = -srcClipToView[i];
                if ((r == 1) != (c == 1)) {
                    srcClipToPrev[i] = -srcClipToPrev[i];
                    srcPrevToClip[i] = -srcPrevToClip[i];
                }
            }
        }
    }

    float mViewToClip[16], mClipToView[16], mClipToPrev[16], mPrevToClip[16];
    if (Cvar_Get("pt_dlss_fg_mat_transpose", "0", 0)->integer) {
        mat4_transpose(mViewToClip, srcViewToClip);
        mat4_transpose(mClipToView, srcClipToView);
        mat4_transpose(mClipToPrev, srcClipToPrev);
        mat4_transpose(mPrevToClip, srcPrevToClip);
    } else {
        memcpy(mViewToClip, srcViewToClip, sizeof(mViewToClip));
        memcpy(mClipToView, srcClipToView, sizeof(mClipToView));
        memcpy(mClipToPrev, srcClipToPrev, sizeof(mClipToPrev));
        memcpy(mPrevToClip, srcPrevToClip, sizeof(mPrevToClip));
    }

    /* THE WORLD-SPACE CAMERA FRAME, WHICH USED TO BE ALL ZEROS.

       NVSDK_NGX_DLSSG_Opt_Eval_Params carries cameraPos / cameraUp / cameraRight /
       cameraFwd and nothing here ever filled them in, so "= {}" handed DLSS-G a camera
       sitting at the world origin with a zero-length orientation basis. Taken from the
       INVERSE VIEW matrix rather than from the refdef's view angles, so they are the same
       camera the V and P matrices describe by construction - a second, independently
       derived frame would be one more convention to get wrong.

       Column-major, translation in elements 12..14 (the layout the whole tree uses), so
       column 0 is right, column 1 is up, column 2 is BACKWARD for the usual right-handed
       view matrix that looks down -Z. pt_dlss_fg_camfwd_sign flips that if this tree's
       convention turns out to be the other one; pt_dlss_fg_cambasis 0 restores the old
       all-zero behaviour for an A/B. */
    float fgCamPos[3] = { 0.0f, 0.0f, 0.0f };
    float fgCamRight[3] = { 0.0f, 0.0f, 0.0f };
    float fgCamUp[3] = { 0.0f, 0.0f, 0.0f };
    float fgCamFwd[3] = { 0.0f, 0.0f, 0.0f };

    if (Cvar_Get("pt_dlss_fg_cambasis", "1", 0)->integer) {
        const float *iv = &(*ubo->invV)[0];

        /* THE FORWARD SIGN IS RESOLVED AGAINST THE REFDEF, NOT GUESSED.

           Column 2 of the inverse view matrix is the world-space direction of view-space
           +Z, and whether that is forward or backward is a convention this tree does not
           state anywhere. The evidence points both ways: primary_rays.rgen stores
           view_pos_curr.z as a DEPTH interchangeable with a positive radial distance,
           which says +Z is forward - but reflect_refract.rgen wraps the same quantity in
           abs(), which would be pointless if it were always positive.

           So do not pick. The refdef's view angles give the true world-space forward
           independently; dot the two and flip if they disagree. Costs one dot product per
           frame and cannot be wrong. pt_dlss_fg_camfwd_sign overrides it (-1 / 1) if the
           automatic choice ever needs to be forced. */
        float fwdSign = 1.0f;
        const int fwdOverride = Cvar_Get("pt_dlss_fg_camfwd_sign", "0", 0)->integer;
        if (fwdOverride != 0) {
            fwdSign = (fwdOverride < 0) ? -1.0f : 1.0f;
        } else if (vkpt_refdef.fd) {
            vec3_t ref_fwd, ref_right, ref_up;
            AngleVectors(vkpt_refdef.fd->viewangles, ref_fwd, ref_right, ref_up);
            const float d = ref_fwd[0] * iv[8] + ref_fwd[1] * iv[9] + ref_fwd[2] * iv[10];
            if (d < 0.0f)
                fwdSign = -1.0f;
        }

        for (int i = 0; i < 3; i++) {
            fgCamRight[i] = iv[0 + i];
            fgCamUp[i]    = iv[4 + i];
            fgCamFwd[i]   = iv[8 + i] * fwdSign;
            fgCamPos[i]   = iv[12 + i];
        }

        /* One-shot, so the resolved convention is on the record rather than inferred
           from how the picture looks. */
        {
            static int announced = 0;
            if (!announced) {
                announced = 1;
                Com_Printf("DLSS-G: camera basis from invV, forward sign %+.0f "
                    "(pos %.1f %.1f %.1f, fwd %.2f %.2f %.2f)\n", fwdSign,
                    iv[12], iv[13], iv[14],
                    iv[8] * fwdSign, iv[9] * fwdSign, iv[10] * fwdSign);
            }
        }

        /* Normalize: a view matrix carrying any scale would otherwise hand NGX a basis
           that is not unit length, and these are direction inputs. */
        float *axes[3] = { fgCamRight, fgCamUp, fgCamFwd };
        for (int a = 0; a < 3; a++) {
            float len = sqrtf(axes[a][0] * axes[a][0]
                            + axes[a][1] * axes[a][1]
                            + axes[a][2] * axes[a][2]);
            if (len > 1e-6f) {
                for (int i = 0; i < 3; i++)
                    axes[a][i] /= len;
            }
        }
    }

    NVSDK_NGX_Dimensions renderSize = {
        qvk.extent_render.width,
        qvk.extent_render.height
    };

    /* Frame generation reads its OWN depth image, in inverse-depth space. See the block
       comment at the FG depth store in checkerboard_interleave.comp. pt_dlss_fg_depthmode 0
       goes back to the shared linear DLSS_DEPTH buffer that super resolution uses, which is
       what produced the glass artifacts. */
    const int fgDepthMode = Cvar_Get("pt_dlss_fg_depthmode", "1", 0)->integer;
    const int fgDepthImage = fgDepthMode ? VKPT_IMG_DLSS_FG_DEPTH : VKPT_IMG_DLSS_DEPTH;

    float fovYRadians = 0.0f;
    float aspect = (outHeight > 0) ? ((float)outWidth / (float)outHeight) : 1.0f;
    if (vkpt_refdef.fd) {
        fovYRadians = vkpt_refdef.fd->fov_y * (float)M_PI / 180.0f;
    }

    float fgJitterSign = (float)Cvar_Get("pt_dlss_jitter_sign", "-1", CVAR_ARCHIVE)->integer;
    if (fgJitterSign != 1.0f && fgJitterSign != -1.0f)
        fgJitterSign = 1.0f;

    float fgMvecScaleX = (float)renderSize.Width;
    float fgMvecScaleY = (float)renderSize.Height;
    if (cvar_pt_dlss_fg_mvscale && cvar_pt_dlss_fg_mvscale->value != 0.0f) {
        fgMvecScaleX = cvar_pt_dlss_fg_mvscale->value;
        fgMvecScaleY = cvar_pt_dlss_fg_mvscale->value;
    }

    /* DLSS-G uses this to tell that real frames are advancing. The SDK marks it
       optional, but it costs nothing and removes a guess. */
    const int fgMvecSign = Cvar_Get("pt_dlss_fg_mvsign", "1", 0)->integer < 0 ? -1 : 1;

    /* The count the caller's Evaluate loop runs to: the one the feature was just
       validated for. */
    ev->generated_frames = DLSSGGeneratedFrames();
    ev->depth_image = fgDepthImage;


    /* THE FRAME HAS NO HUD IN IT, SO SAY SO. The 2D layer (status bar, crosshair,
       console notify lines) is drawn onto each swapchain image AFTER frame
       generation, so VKPT_IMG_DLSS_OUTPUT is already the HUD-less image the SDK
       describes for pHudless. Handing the same resource over in both roles makes
       the guide's identity hold exactly - Backbuffer = UI + (1 - a) * Hudless with
       UI = 0 everywhere - and tells the runtime that nothing in the frame is UI.
       Without either hint, DLSS-G runs its own UI-detection heuristics, which look
       for static, saturated, high-contrast content, i.e. a stationary laser beam
       in a still camera. pt_dlss_fg_hudless 0 restores the old no-hint behaviour
       for an A/B. */
    ev->hudless = Cvar_Get("pt_dlss_fg_hudless", "1", 0)->integer ? qtrue : qfalse;

    d->renderWidth = renderSize.Width;
    d->renderHeight = renderSize.Height;

    /* MEASURED THE HARD WAY. The Super Resolution path passes
       InMVScaleX/Y = the render extent (DLSS.c:894), which means
       VKPT_IMG_PT_DLSS_MOTION holds NORMALIZED motion and the scale is what turns
       it into pixels. DLSS-G's mvecScale is the same kind of multiplier, so it
       needs the render extent too.

       This was 1.0 at first, on the theory that DLSS-G wanted vectors already in
       [-1,1]. That made the applied motion ~3000x too small, so every interpolated
       frame came out a near-copy of one endpoint: the presented frame rate doubled
       while the motion still stepped at the render rate, which looks SLOWER than
       frame generation switched off, and only a very fast camera produced enough
       motion to show any warping at all. Matt spotted it as "the movement doesn't
       look smooth" while the counter read double.

       pt_dlss_fg_mvscale overrides it so the convention stays testable rather than
       re-derived: 0 = render extent, anything else is used literally. */
    d->mvecScaleX = fgMvecScaleX * (float)fgMvecSign;
    d->mvecScaleY = fgMvecScaleY * (float)fgMvecSign;

    memcpy(d->cameraPos, fgCamPos, sizeof(d->cameraPos));
    memcpy(d->cameraUp, fgCamUp, sizeof(d->cameraUp));
    memcpy(d->cameraRight, fgCamRight, sizeof(d->cameraRight));
    memcpy(d->cameraFwd, fgCamFwd, sizeof(d->cameraFwd));

    d->cameraNear = vkpt_refdef.z_near;
    d->cameraFar = vkpt_refdef.z_far;
    d->cameraFOV = fovYRadians;
    d->cameraAspectRatio = aspect;

    /* SAME SIGN CONVENTION AS SUPER RESOLUTION. DLSSApply() multiplies the jitter
       by pt_dlss_jitter_sign (default -1) before handing it over, because Q2RTX never
       jitters a projection matrix - primary_rays.rgen samples at
       (pixel_centre + sub_pixel_jitter), and sampling toward +j puts scene content at
       -j, so the equivalent projection jitter is negated. This path was passing the
       RAW offset, i.e. the opposite sign to the one super resolution uses.

       A wrong-signed jitter displaces content by a sub-pixel amount that flips every
       frame. Invisible when the camera is still; reads as judder as soon as it turns,
       which is exactly how it showed up. */
    d->jitterOffsetX = ubo->sub_pixel_jitter[0] * fgJitterSign;
    d->jitterOffsetY = ubo->sub_pixel_jitter[1] * fgJitterSign;

    memcpy(d->cameraViewToClip, mViewToClip, sizeof(d->cameraViewToClip));
    memcpy(d->clipToCameraView, mClipToView, sizeof(d->clipToCameraView));
    memcpy(d->clipToPrevClip, mClipToPrev, sizeof(d->clipToPrevClip));
    memcpy(d->prevClipToClip, mPrevToClip, sizeof(d->prevClipToClip));

    /* VKPT_IMG_DLSS_OUTPUT is linear HDR - tone mapping happens after this point. */
    /* NOT "is our colour buffer linear HDR" - the SDK comment on this field says
       "full HDR (RENDERING TO AN HDR MONITOR)". It describes the OUTPUT path, not the
       format of the buffer we hand over, and we were passing 1 on an SDR swapchain.

       The cost was visible and constant: dumped side by side, the generated frame had
       the same geometry and view as the real one but its highlights were crushed - a
       blown-out white window came back dull amber, the strip light came back orange -
       while the mid-tones lifted (mean 86 vs 62 in sRGB). Every generated frame
       therefore looked wrong in any scene with a bright light in it, which at 2x is
       every other frame presented, and reads as constant artifacting.

       Note the SR path a few hundred lines up passes NVSDK_NGX_DLSS_Feature_Flags_IsHDR
       unconditionally and that is CORRECT - for Super Resolution the flag means the
       INPUT is HDR linear. Same word, different question. Do not "make them consistent". */
    d->colorBuffersHDR = qvk.surf_is_hdr ? 1 : 0;

    /* VKPT_IMG_DLSS_DEPTH is LINEAR view depth, not a reversed hardware depth
       buffer - the SR/RR features are created with
       NVSDK_NGX_DLSS_Depth_Type_Linear. DLSS-G has no equivalent "depth type"
       parameter, so if the interpolation misbehaves around depth discontinuities
       this is a prime suspect. */
    /* A/B KNOBS FOR THE INPUT CONVENTIONS.

       The compare instrument measures the generated frame sitting ~100% of a frame
       step from the real one when it should be ~50%, i.e. on top of an endpoint
       rather than between the two. Neither split fields nor mvecScale changed it, so
       what remains is a convention mismatch in what we hand DLSS-G. These are all
       per-frame Opt_Eval fields, so they take effect immediately - no feature
       recreation, no rebuild, sweepable in one session.

         pt_dlss_fg_mvsign    -1 flips the motion vector direction. The guide says the
                              buffer must describe motion from the CURRENT frame to the
                              PREVIOUS one; Q2RTX's DLSS motion may run the other way,
                              and a sign error moves everything backwards, which
                              interpolation resolves toward an endpoint.
         pt_dlss_fg_cammotion 0 says camera motion is NOT already baked into the mvecs,
                              so DLSS-G derives it from the matrices instead.
         pt_dlss_fg_depthinv  1 for reversed-Z depth. VKPT_IMG_DLSS_DEPTH is linear view
                              depth, so 0 should be right - but it has never been tested
                              against 1, and getting it wrong breaks disocclusion. */
    /* 1 with the FG depth image, because it holds 1/|d| - DLSS-G then computes
       lin_depth = |d|, the linear view distance in Quake units. 0 only makes sense
       alongside pt_dlss_fg_depthmode 0. */
    d->depthInverted = fgDepthMode
        ? 1
        : (Cvar_Get("pt_dlss_fg_depthinv", "0", 0)->integer ? 1 : 0);

    d->cameraMotionIncluded = Cvar_Get("pt_dlss_fg_cammotion", "1", 0)->integer ? 1 : 0;
    d->reset = resetAccum ? 1 : 0;
    d->notRenderingGameFrames = qvk.frame_menu_mode ? 1 : 0;

    d->linearizedDepthScale =
        Cvar_Get("pt_dlss_fg_depth_scale", "1.0", 0)->value;
    d->linearizedDepthNearFarPartition =
        Cvar_Get("pt_dlss_fg_depth_partition", "600.0", 0)->value;
    d->minRelativeLinearDepthObjectSeparation =
        Cvar_Get("pt_dlss_fg_depth_separation", "40.0", 0)->value;

    /* FLT_MIN, never 0 - see the comment in dlssg_ngx.hpp. */
    d->motionVectorsInvalidValue =
        Cvar_Get("pt_dlss_fg_mvinvalid", "0", 0)->integer ? 0.0f : FLT_MIN;

    d->multiFrameCount = ev->generated_frames;
    d->multiFrameIndex = 1;    // the caller's, for each generated frame

    /* Undocumented, experimental - see dlssg_desc.h. Both default 0 = parameter not set,
       so leaving them alone reproduces the previous behaviour exactly.
         pt_dlss_fg_indicator 1..3  NVIDIA's on-screen DLSS-G state readout
         pt_dlss_fg_slmode 1        claim Streamline is driving, which is the one
                                    structural difference between this integration
                                    and every title where MFG demonstrably works */
    d->indicatorLevel = (unsigned int)Cvar_Get("pt_dlss_fg_indicator", "0", 0)->integer;
    d->streamlineMode = (unsigned int)Cvar_Get("pt_dlss_fg_slmode", "0", 0)->integer;
}

void DLSSGApply(VkCommandBuffer cmd, qboolean resetAccum)
{
    if (!DLSSGEnabled())
        return;

    const uint32_t outWidth = qvk.extent_unscaled.width;
    const uint32_t outHeight = qvk.extent_unscaled.height;

    /* Same value the Evaluate loop below counts up to, read once so the feature is
       created for exactly the multiplier this frame is about to ask it for. */
    const unsigned int fgGeneratedFrames = DLSSGGeneratedFrames();

    if (!ValidateDLSSGFeature(cmd, outWidth, outHeight,
                              qvk.extent_render.width, qvk.extent_render.height,
                              fgGeneratedFrames))
        return;

    DLSSGEvaluation ev;
    DLSSGDescribeEvaluation(resetAccum, &ev);

    NVSDK_NGX_Dimensions outSize = { outWidth, outHeight };
    /* THE SIZE THE DEPTH AND MOTION IMAGES ARE MADE AT, NOT THE RENDER EXTENT.
       Since 11-06 they are made for the largest reachable render scale
       (get_taa_image_extent: photo mode's 100% under pt_photo_mode_reserve 1, or the
       top of DRS's range) and the frame fills a corner of them - the subrect
       DLSSGDescribeEvaluation names (mvecs/depthSubrectSize = extent_render).
       A Vulkan resource carries no size of its own: NGX believes the Width/Height in
       the image view info. Declaring the render extent (pt_dlss 1 at viewsize 50 =
       half of what the image really is) put DLSS-G's depth and motion vectors out of
       register with the frame - generated-frame artifacts on Vulkan only, because a
       D3D12 resource reports its real size itself. Super Resolution made the same
       switch on 11-06 (DLSSApply's imageSize). */
    NVSDK_NGX_Dimensions imageSize = {
        qvk.extent_taa_images.width,
        qvk.extent_taa_images.height
    };
    const int fgDepthImage = ev.depth_image;

    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_OUTPUT]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_DEPTH]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_DLSS_FG_DEPTH]);
    BARRIER_COMPUTE(cmd, qvk.images[VKPT_IMG_PT_DLSS_MOTION]);

    NVSDK_NGX_Resource_VK backbuffer = ToNGXResource(
        qvk.images[VKPT_IMG_DLSS_OUTPUT], qvk.images_views[VKPT_IMG_DLSS_OUTPUT],
        outSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);

    NVSDK_NGX_Resource_VK depth = ToNGXResource(
        qvk.images[fgDepthImage], qvk.images_views[fgDepthImage],
        imageSize, VK_FORMAT_R32_SFLOAT, false);

    NVSDK_NGX_Resource_VK mvecs = ToNGXResource(
        qvk.images[VKPT_IMG_PT_DLSS_MOTION], qvk.images_views[VKPT_IMG_PT_DLSS_MOTION],
        imageSize, VK_FORMAT_R16G16B16A16_SFLOAT, false);

    NVSDK_NGX_Parameter_SetULL(dlssObj.pParams,
        NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, (unsigned long long)qvk.frame_counter);

    /* Multi Frame Generation: Evaluate runs once per generated frame, each writing its
       own output image, with multiFrameIndex counting 1..multiFrameCount. */
    const unsigned int generatedFrames = ev.generated_frames;

    /* ONE SUBMIT PER EVALUATE, instead of batching all N into the caller's buffer.

       This is the last structural difference between this integration and the ones that
       work. MEASURED: at 3x and 4x every generated frame comes back at the SAME phase -
       the midpoint - and in two dumps the images were byte-identical, while the runtime's
       own on-screen indicator correctly reports "4x". So MultiFrameCount is received and
       MultiFrameIndex is not being acted on.

       The guide (page 25) describes the sequence as evaluate -> present -> evaluate the
       next: "After the EvaluateFeature call for the first generated frame COMPLETES,
       present this frame immediately... Call EvaluateFeature again for each subsequent
       generated frame." dxvk-remix, which does multi-frame on NGX-direct in Vulkan with
       no Streamline, likewise puts its frame-generation work out per frame rather than
       batching. We record all N Evaluates into one command buffer and submit once, so if
       the runtime's per-index state advances on SUBMISSION rather than on the recorded
       call, all N read the same state and produce the same image. That fits every
       observation, including the indicator reporting the right multiplier.

       pt_dlss_fg_split_eval 0 keeps the old batched behaviour byte-for-byte. */
    static cvar_t *cv_split_eval = NULL;
    if (!cv_split_eval)
        cv_split_eval = Cvar_Get("pt_dlss_fg_split_eval", "0", 0);
    const bool splitEval = cv_split_eval->integer != 0 && generatedFrames > 1;

    const bool fgHdr10 = vkpt_dlssg_hdr_active();
    const VkExtent2D outSize2D = { outSize.Width, outSize.Height };

    for (unsigned int genIndex = 1; genIndex <= generatedFrames; genIndex++)
    {
    /* Each Evaluate gets its own command buffer and its own submit. The caller's `cmd`
       is left untouched and is still submitted later with the blits that read these
       images, so ordering on the queue stays correct: our submits land first. */
    VkCommandBuffer evalCmd = cmd;
    if (splitEval)
        evalCmd = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);
    const int outImg = DLSSGOutputImageIndex(genIndex);
    BARRIER_COMPUTE(evalCmd, qvk.images[outImg]);

    /* HDR: DLSS-FG wants HDR10/PQ, the frame is scRGB - see dlssg_hdr.c.
       Encoded once, into whichever buffer the FIRST evaluate is recorded in, so
       it runs before DLSS-FG reads the frame even with split submissions. */
    if (genIndex == 1 && fgHdr10)
        vkpt_dlssg_hdr_convert(evalCmd, 0, false, outSize2D);

    NVSDK_NGX_Resource_VK outputInterp = ToNGXResource(
        qvk.images[outImg], qvk.images_views[outImg],
        outSize, VK_FORMAT_R16G16B16A16_SFLOAT, true);

    ev.desc.multiFrameIndex = genIndex;
    DLSSG_EvalInputs in = {
        .pBackbuffer = &backbuffer,
        .pDepth = &depth,
        .pMotionVectors = &mvecs,
        .pOutputInterpolated = &outputInterp,
        // the HUD-less hint: see DLSSGDescribeEvaluation
        .pHudless = ev.hudless ? &backbuffer : NULL,
        .desc = &ev.desc,
    };

    unsigned int res = DLSSG_EvaluateFeature(evalCmd, dlssgFeature, dlssObj.pParams, &in);

    if (res != (unsigned int)NVSDK_NGX_Result_Success) {
        Com_EPrintf("DLSS-G: evaluate failed on generated frame %u/%u: 0x%08x"
                    " - see DLSSTemp/nvngx_dlssg*.log\n", genIndex, generatedFrames, res);
        /* Evaluate failures are usually structural (bad resource, wrong size), not
           transient, so stop rather than repeat the message every frame. */
        /* Submit anyway before bailing: the buffer was begun by us and the driver will
           complain about an abandoned recording otherwise. */
        if (splitEval)
            vkpt_submit_command_buffer_simple(evalCmd, qvk.queue_graphics, false);
        dlssgFailed = qtrue;
        return;
    }

    /* THE SUBMIT THAT IS THE WHOLE POINT. Each Evaluate becomes its own submission so
       the runtime sees N distinct pieces of work rather than one batched buffer.
       `all_gpus` is false: frame generation already requires device_count == 1. */
    if (splitEval)
        vkpt_submit_command_buffer_simple(evalCmd, qvk.queue_graphics, false);
    }

    /* Back to scRGB for everything downstream: the real frame and each generated
       one. `cmd` is submitted after the split evaluates, so this follows them. */
    if (fgHdr10) {
        vkpt_dlssg_hdr_convert(cmd, 0, true, outSize2D);
        for (unsigned int genIndex = 1; genIndex <= generatedFrames; genIndex++)
            vkpt_dlssg_hdr_convert(cmd, (int)genIndex, true, outSize2D);
    }
}
