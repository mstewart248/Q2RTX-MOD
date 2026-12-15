/*
The D3D12 renderer's entry points (vid_rtx 3): the refresh hooks, the frame
loop, init and shutdown. See ROADMAP.md for what each phase adds.

A FRAME
    R_LatencySleep  NVIDIA Reflex's sleep (reflex_nvapi.c), before the client
                    samples input
    R_BeginFrame    resize if asked; wait for DXGI (frame latency object) and
                    for this frame slot's fence; reset its allocator and the
                    frame list; frame target COPY_SOURCE -> RENDER_TARGET, clear
    R_RenderFrame   the 3D view: vkpt's CPU half (frontend.c), then the
                    world pass (world.c) into the frame target
    R_Draw*         fill vkpt's 2D queue, on the CPU
    R_EndFrame      make textures for images registered since; draw the 2D
                    queue; copy the target to the backbuffer; execute the
                    upload batch, then the frame list; signal; present

The upload batch (textures, the sampler table) is a separate command list that
always executes before the frame's, on the same queue.
*/

#include "d3d12pt.h"
#include "../vkpt/material.h"   // MAT_SyncUploadScales (R_BeginFrame_D3D12)
#include "common/cpuprof.h"     // Sys_Microseconds (vid_present_stats)
#include "../../client/client.h"    // SCR_SetHudAlpha (R_BeginFrame_D3D12), as vkpt/main.c

static enum {
    STAGE_NONE,
    STAGE_WINDOW,       // VID_Init
    STAGE_FRONTEND,     // materials, images, models
    STAGE_DEVICE,
    STAGE_SWAPCHAIN,
    STAGE_TEXTURES,
    STAGE_WORLD,        // the 3D view - may have failed on its own (world.c says so)
    STAGE_DRAW,         // everything: running
} stage;

static bool world_notice_shown;

static void R_Shutdown_D3D12(bool total);

static void d3d12_info_f(void)
{
    d3d12_print_info();
}

static void d3d12_vram_f(void)
{
    d3d12_print_vram();
}

/* ------------------------------------------------------------------------- */
/* INIT / SHUTDOWN                                                            */
/* ------------------------------------------------------------------------- */

static ref_type_t R_Init_D3D12(bool total)
{
    // like vkpt: a vid_restart is a full shutdown and init either way
    (void)total;

    Com_Printf("------- R_Init (D3D12 path tracer, experimental) -------\n");
    registration_sequence = 1;
    world_notice_shown = false;

    if (!VID_Init(GAPI_D3D12))
        goto fail;
    stage = STAGE_WINDOW;

    d3d12_frontend_init();
    IMG_Init();
    IMG_GetPalette();
    MOD_Init();
    stage = STAGE_FRONTEND;

    if (!d3d12_device_init())
        goto fail;
    stage = STAGE_DEVICE;
    // the map load's "Map load VRAM:" line (common.c) from here on
    d3d12_vram_hook(true);
    // NGX's ~2 s start, alongside the rest of this one, instead of in the first map's load
    d3d12_frontend_ngx_prestart();
    // ray traced sound: its own queue, scene and set (sound_trace.c)
    d3d12_sound_init();

    if (!d3d12_swapchain_create())
        goto fail;
    stage = STAGE_SWAPCHAIN;

    // NVIDIA Reflex, through NVAPI on this device
    d3d12_reflex_init();

    if (!d3d12_textures_init())
        goto fail;
    stage = STAGE_TEXTURES;

    // without the 3D view the renderer still runs: the console and menus work
    if (!d3d12_world_init()) {
        Com_WPrintf("D3D12: the 3D view failed to start - only the 2D layer is drawn\n");
        d3d12_world_shutdown();
    }
    stage = STAGE_WORLD;
    d3d12_frontend_world_init();

    if (!d3d12_draw_init())
        goto fail;
    stage = STAGE_DRAW;

    // (profiler_dump and vkpt's other device-free commands: d3d12_frontend_init)
    Cmd_AddCommand("d3d12_info", d3d12_info_f);
    Cmd_AddCommand("d3d12_vram", d3d12_vram_f);

    Com_Printf("D3D12: the world and its models path traced and lit, with the physical sky, fog, "
               "glass, water, particles, beams, sprites, blood and NVIDIA Flow, DLSS / Ray Reconstruction, frame generation "
               "and HDR. d3d12_show <image> shows a G-buffer image, d3d12_info lists the GPU's features, d3d12_vram where the video memory goes, "
               "profiler 1 the GPU times (2 frame time and fps graphs), pt_ser 1-3 the SER A/B.\n");
    Com_Printf("----------------------------------\n");
    return REF_TYPE_D3D12;

fail:
    Com_SetLastError("the D3D12 renderer failed to start - see the console");
    R_Shutdown_D3D12(true);
    return REF_TYPE_NONE;
}

static void R_Shutdown_D3D12(bool total)
{
    (void)total;
    vkpt_texture_on_gpu_hook = NULL;

    if (stage >= STAGE_DEVICE)
        d3d12_wait_idle();
    d3d.frame_open = false;
    Cmd_RemoveCommand("d3d12_info");
    Cmd_RemoveCommand("d3d12_vram");
    d3d12_vram_hook(false);
    d3d12_frontend_clear_stretch_pics();

    if (stage >= STAGE_FRONTEND) {
        d3d12_frontend_shutdown();
        // every image's IMG_Unload: textures go to the deferred release list
        IMG_FreeAll();
    }

    if (stage >= STAGE_DRAW)
        d3d12_draw_shutdown();
    if (stage >= STAGE_DEVICE) {
        d3d12_timers_shutdown();
        d3d12_reflex_shutdown();
        d3d12_sound_shutdown();
    }
    if (stage >= STAGE_WORLD)
        d3d12_world_shutdown();
    if (stage >= STAGE_TEXTURES)
        d3d12_textures_shutdown();
    if (stage >= STAGE_SWAPCHAIN)
        d3d12_swapchain_destroy();
    if (stage >= STAGE_DEVICE)
        d3d12_device_shutdown();

    if (stage >= STAGE_FRONTEND) {
        IMG_Shutdown();
        d3d12_frontend_mesh_shutdown();
        MOD_Shutdown();
    }
    if (stage >= STAGE_WINDOW)
        VID_Shutdown();

    stage = STAGE_NONE;
}

/* ------------------------------------------------------------------------- */
/* REGISTRATION                                                               */
/* ------------------------------------------------------------------------- */

static void R_BeginRegistration_D3D12(const char *map)
{
    d3d12_frontend_begin_registration(map);
}

static void R_EndRegistration_D3D12(void)
{
    // the images freed below may still be read by a frame in flight; a map
    // load can afford to wait for them
    if (stage == STAGE_DRAW)
        d3d12_wait_idle();
    d3d12_frontend_end_registration();
}

/* ------------------------------------------------------------------------- */
/* FRAMES                                                                     */
/* ------------------------------------------------------------------------- */

// the frame's generated frames (d3d12_frontend_dlssg_record), for R_EndFrame
static unsigned int fg_generated;

static void R_RenderFrame_D3D12(refdef_t *fd, int waterLevel)
{
    if (stage != STAGE_DRAW || !d3d.frame_open)
        return;

    // cpu_bench owns the screen while it runs (a 2D pic), as on Vulkan
    if (d3d12_frontend_cpu_bench_draw(fd))
        return;

    d3d12_world_frame_t frame;
    if (!d3d12_frontend_prepare_frame(fd, waterLevel, &frame)) {
        if (!world_notice_shown && !(fd->rdflags & RDF_NOWORLDMODEL)) {
            world_notice_shown = true;
            Com_Printf("D3D12: %s - the 3D view stays black.\n",
                       d3d12_world_ready() ? "no world loaded" : "the 3D view did not start");
        }
        return;
    }
    CPUPROF_DETAIL_BEGIN(RECORD);   // the profiler's CPU breakdown (cpuprof.h)
    const bool drawn = d3d12_world_render(d3d.cmd, &frame);
    CPUPROF_DETAIL_END(RECORD);
    // R_EndFrame_RTX's DLSSGApply, here where the frame's images are at hand: the
    // real frame is on the frame target already, as vkpt blits it before evaluating
    if (drawn && frame.dlss) {
        fg_generated = d3d12_frontend_dlssg_record(d3d.cmd);
        // pt_dlss_fg_show 1: the first generated frame in the real one's place on screen
        if (fg_generated && d3d12_frontend_fg_show_generated())
            d3d12_world_blit_generated(d3d.cmd, 1, d3d12_rtv(D3D12_RTV_FRAME_TARGET));
    }
    // a picture of the 3D alone, before R_EndFrame puts the 2D over it (R_GrabView)
    if (drawn)
        d3d12_grab_view_record(d3d.cmd);
    d3d12_frontend_finish_frame(drawn);
}

static void R_LightPoint_D3D12(const vec3_t origin, vec3_t light)
{
    (void)origin;
    VectorSet(light, 1, 1, 1);  // as vkpt's: lighting is the path tracer's business
}

static void R_BeginFrame_D3D12(void)
{
    if (stage != STAGE_DRAW || d3d.frame_open)
        return;

    /* A SLOW BEGIN FRAME SAYS WHERE (11-14): two of Matt's dip captures spent 11.4
       and 11.8 ms of WORK here, the waits taken out - its parts to the log when
       they come to 4 ms. */
    uint64_t mark[10];
    int marks = 0;
    mark[marks++] = Sys_Microseconds();

    // the GPU stopped (a hang or a fault): nothing more can be drawn, and NVIDIA Flow
    // died on the next frame's allocations (11-13) - the report, then a plain error
    if (d3d12_device_lost())
        Com_Error(ERR_FATAL, "D3D12: the GPU stopped (device removed) - the console and logs/gpu_crash.txt "
                  "say where");

    // frame generation on or off: the swapchain moves queues between frames
    d3d12_frontend_fg_begin_frame();
    fg_generated = 0;
    mark[marks++] = Sys_Microseconds();     // 1: frame generation

    if (!d3d12_swapchain_update())
        return;     // minimized, or the resize failed: no frame
    mark[marks++] = Sys_Microseconds();     // 2: swapchain

    // vid_present_stats: the two places this thread blocks for a frame; timed
    // always, for the profiler's CPU frame time (cpuprof.h's CPUPROF_WAITED)
    const bool present_stats = d3d12_frontend_present_stats_on();
    uint64_t t = Sys_Microseconds();
    d3d12_swapchain_wait();
    const uint64_t present_wait_us = Sys_Microseconds() - t;

    d3d12_frame_t *frame = &d3d.frames[d3d.frame_index];
    t = Sys_Microseconds();
    d3d12_wait_fence(frame->fence_value);
    const uint64_t fence_us = Sys_Microseconds() - t;
    CPUPROF_WAITED(present_wait_us + fence_us);
    CPUPROF_DETAIL_ADD(WAIT_BEGIN, present_wait_us + fence_us);
    CPUPROF_DETAIL_ADD(WAIT_FENCE, fence_us);
    if (present_stats)
        d3d12_frontend_present_stats(fence_us, present_wait_us);
    mark[marks++] = Sys_Microseconds();     // 3: the waits (taken out below)
    d3d12_collect_garbage(false);
    mark[marks++] = Sys_Microseconds();     // 4: garbage

    if (!D3D_CHECK(ID3D12CommandAllocator_Reset(frame->allocator)) ||
        !D3D_CHECK(ID3D12GraphicsCommandList4_Reset(d3d.cmd, frame->allocator, NULL)))
        return;
    d3d.frame_open = true;
    mark[marks++] = Sys_Microseconds();     // 5: allocators
    d3d12_timers_frame_begin();
    mark[marks++] = Sys_Microseconds();     // 6: the profiler (and a capture's log)

    // (the copies recorded here are the profiler's TEXTURE_UPLOAD)
    d3d12_timers_mark(PROFILER_TEXTURE_UPLOAD, PROFILER_START);
    // a material's rough_scale / metal_scale / emissive_scale changed: those maps
    // are made again at their new size, just below (vkpt/material.c)
    MAT_SyncUploadScales();
    d3d12_textures_begin_frame();
    mark[marks++] = Sys_Microseconds();     // 7: textures
    // R_BeginFrame_RTX's vkpt_vertex_buffer_upload_models, after the textures
    d3d12_frontend_upload_models();
    mark[marks++] = Sys_Microseconds();     // 8: models
    d3d12_timers_mark(PROFILER_TEXTURE_UPLOAD, PROFILER_STOP);

    D3D12_RESOURCE_BARRIER b = { 0 };
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = d3d.frame_target;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    ID3D12GraphicsCommandList4_ResourceBarrier(d3d.cmd, 1, &b);

    static const float black[4] = { 0.f, 0.f, 0.f, 1.f };
    ID3D12GraphicsCommandList4_ClearRenderTargetView(d3d.cmd, d3d12_rtv(D3D12_RTV_FRAME_TARGET), black, 0, NULL);

    // as R_BeginFrame_RTX ends: the HUD starts every frame fully visible. Photo mode
    // (the shared evaluate_reference_mode) fades it to 0 once accumulation is done and
    // only ever sets it while it runs, so without this the HUD stayed hidden after
    // leaving photo mode - until a short second visit left it at 1 again (11-14)
    SCR_SetHudAlpha(1.f);

    mark[marks++] = Sys_Microseconds();     // 9: the rest
    {
        double ms[10];
        for (int i = 1; i < marks; i++)
            ms[i] = (double)(mark[i] - mark[i - 1]) * 1e-3;
        const double work = (double)(mark[marks - 1] - mark[0]) * 1e-3 - ms[3];
        // d3d12_slow_log 1 = the line below (Matt 12-01: it filled the console
        // every frame on Doom 3 maps, so it is off unless asked for). Live.
        static cvar_t *slow_log;
        if (!slow_log)
            slow_log = Cvar_Get("d3d12_slow_log", "0", 0);
        if (slow_log->integer && work >= 4.0) {
            Con_SkipNotify(true);
            // the textures step's (EDITED IN PLACE, textures.c): made new, rewritten
            int made, edited;
            double made_mb, edited_mb;
            d3d12_textures_frame_stats(&made, &made_mb, &edited, &edited_mb);
            Com_Printf("D3D12: slow begin frame %.1f ms of work (waits %.1f apart) - frame generation %.1f, "
                       "swapchain %.1f, garbage %.1f, allocators %.1f, profiler %.1f, textures %.1f "
                       "(%d made %.1f MB, %d rewritten %.1f MB), models %.1f, rest %.1f\n", work, ms[3], ms[1],
                       ms[2], ms[4], ms[5], ms[6], ms[7], made, made_mb, edited, edited_mb, ms[8], ms[9]);
            Con_SkipNotify(false);
        }
    }
}

static void R_EndFrame_D3D12(void)
{
    if (!d3d.frame_open) {
        d3d12_frontend_clear_stretch_pics();
        return;
    }

    // Reflex, where vkpt marks them: the frame's simulation is over, its submission starts
    d3d12_reflex_marker(D3D12_REFLEX_SIMULATION_END);
    d3d12_reflex_marker(D3D12_REFLEX_RENDERSUBMIT_START);

    // profiler 1: the GPU times over the HUD; tm_debug's line
    d3d12_timers_draw();
    d3d12_frontend_draw_debug();

    // the profiler's HUD_PRESENT: from here to the list's end
    d3d12_timers_mark(PROFILER_HUD_PRESENT, PROFILER_START);

    // images the HUD or menus registered since R_BeginFrame are drawn below
    d3d12_textures_begin_frame();

    d3d12_draw_submit(d3d.cmd, d3d12_rtv(D3D12_RTV_FRAME_TARGET), d3d.width, d3d.height);

    /* With frame generation the swapchain is on the present queue, and every frame -
       menus and photo mode too, as one present - goes out through fg_present.c's thread
       (swapchain.c's comment): each generated frame and the same HUD over it into a
       present source of this frame's set, the real frame copied into its own. */
    const bool fg = d3d12_fg_mode_active();
    const int set = (int)(d3d.frame_counter % D3D12_FG_SETS);
    const unsigned int generated = fg ? fg_generated : 0;
    // pt_dlss_fg_show 1 puts the first generated frame on screen alone, once per real
    // frame, as Vulkan's (no group): the frame target holds it (R_RenderFrame)
    const unsigned int presented = generated && d3d12_frontend_fg_show_generated() ? 0 : generated;
    if (fg) {
        for (unsigned int k = 1; k <= presented; k++) {
            d3d12_fg_source_begin(d3d.cmd, set, (int)k);
            d3d12_world_blit_generated(d3d.cmd, k, d3d12_fg_source_rtv(set, (int)k));
            d3d12_draw_submit(d3d.cmd, d3d12_fg_source_rtv(set, (int)k), d3d.width, d3d.height);
            d3d12_fg_source_end(d3d.cmd, set, (int)k);
        }
        // its source 0, made with the first frame on the present queue
        if (!d3d12_fg_sources(0))
            Com_EPrintf("D3D12: no present source for the frame\n");
        d3d12_fg_record_real(d3d.cmd, set);
    } else {
        d3d12_swapchain_record_copy(d3d.cmd);
    }

    d3d12_timers_mark(PROFILER_HUD_PRESENT, PROFILER_STOP);
    d3d12_timers_frame_end(d3d.cmd);
    d3d12_frame_t *frame = &d3d.frames[d3d.frame_index];
    bool closed = D3D_CHECK(ID3D12GraphicsCommandList4_Close(d3d.cmd));

    d3d12_upload_flush();
    if (closed) {
        if (fg)
            d3d12_frontend_fg_before_submit(set);
        ID3D12CommandList *lists[1] = { (ID3D12CommandList *)d3d.cmd };
        ID3D12CommandQueue_ExecuteCommandLists(d3d.queue, 1, lists);
        d3d12_timers_submitted();
    }
    frame->fence_value = d3d12_signal();
    d3d12_stamp_garbage(frame->fence_value);
    d3d.frame_open = false;

    if (closed) {
        d3d12_reflex_marker(D3D12_REFLEX_RENDERSUBMIT_END);
        // pt_dlss_fg_compare / pt_dlss_fg_dump: this frame's finished images (each read
        // waits for the GPU)
        d3d12_frontend_fg_debug(generated);
        // the present can block (a full queue, vsync): waiting, for the profiler's CPU time
        const uint64_t present_t0 = Sys_Microseconds();
        if (fg) {
            // the real frame's present markers are set on the present thread
            d3d12_frontend_fg_present(set, presented);
        } else {
            d3d12_reflex_marker(D3D12_REFLEX_PRESENT_START);
            d3d12_present();
            d3d12_reflex_marker(D3D12_REFLEX_PRESENT_END);
        }
        const uint64_t present_us = Sys_Microseconds() - present_t0;
        CPUPROF_WAITED(present_us);
        CPUPROF_DETAIL_ADD(WAIT_PRESENT, present_us);
    }

    d3d.frame_index = (d3d.frame_index + 1) % D3D12_FRAMES_IN_FLIGHT;
    d3d.frame_counter++;
    d3d12_frontend_clear_stretch_pics();
}

static void R_ModeChanged_D3D12(int width, int height, int flags, int rowbytes, void *pixels)
{
    (void)rowbytes; (void)pixels;
    Com_DPrintf("D3D12: mode changed %d %d\n", width, height);
    r_config.width = width;
    r_config.height = height;
    r_config.flags = flags;
    d3d.resize_pending = true;
}

static void R_AddDecal_D3D12(decal_t *d)
{
    (void)d;
}

// vid_hdr, once the swapchain is scRGB: the client's screenshots go to .hdr
static bool R_IsHDR_D3D12(void)
{
    return d3d.hdr;
}

/* ------------------------------------------------------------------------- */

void R_RegisterFunctionsD3D12(void)
{
    R_Init = R_Init_D3D12;
    R_Shutdown = R_Shutdown_D3D12;
    R_BeginRegistration = R_BeginRegistration_D3D12;
    R_EndRegistration = R_EndRegistration_D3D12;
    R_SetSky = NULL;                // vkpt's R_SetSky_RTX: d3d12_frontend_register_functions
    R_RenderFrame = R_RenderFrame_D3D12;
    R_LightPoint = R_LightPoint_D3D12;
    R_BeginFrame = R_BeginFrame_D3D12;
    R_EndFrame = R_EndFrame_D3D12;
    R_ModeChanged = R_ModeChanged_D3D12;
    R_AddDecal = R_AddDecal_D3D12;
    // vkpt's R_InterceptKey_RTX, photo mode's free camera (WASD/QE, the DOF wheel):
    // d3d12_frontend_register_functions. A stub here once left the camera deaf.
    R_InterceptKey = NULL;

    R_IsHDR = R_IsHDR_D3D12;
    R_LatencySleep = d3d12_reflex_sleep;
    R_SoundTrace = d3d12_sound_trace;
    // NVIDIA Flow's is vkpt's flow.c: d3d12_frontend_register_functions
    R_FlowEmit = NULL;

    IMG_Load = IMG_Load_D3D12;
    IMG_Unload = IMG_Unload_D3D12;
    // whether a picture has its texture yet is this renderer's (vkpt textures.c
    // vkpt_texture_on_gpu: Doom 3's effect quads, the heat haze, spark lights)
    vkpt_texture_on_gpu_hook = d3d12_texture_on_gpu;
    IMG_ReadPixels = IMG_ReadPixels_D3D12;
    IMG_ReadPixelsHDR = d3d12_read_frame_target_hdr;
    IMG_ReadPixelsTakesHDR = true;      // d3d12_read_frame_target: scRGB / ui_hdr_nits -> sRGB
    // Doom 3's view pictures: the 3D copied off the frame target before the 2D goes
    // on it (swapchain.c THE 3D VIEW ALONE); NULL here left them black (12-14)
    R_GrabView = d3d12_grab_view_want;
    IMG_ReadGrabbedView = d3d12_read_grabbed_view;

    // the 2D functions and model loaders are vkpt's, unchanged
    d3d12_frontend_register_functions();
}
