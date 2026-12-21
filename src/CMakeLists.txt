cmake_minimum_required (VERSION 3.9)
cmake_policy(SET CMP0069 NEW)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

SET(SRC_BASEQ2
	baseq2/g_ai.c
	baseq2/g_chase.c
	baseq2/g_cmds.c
	baseq2/g_combat.c
	baseq2/g_func.c
	baseq2/g_items.c
	baseq2/g_localize.c
	baseq2/g_main.c
	baseq2/g_misc.c
	baseq2/g_monster.c
	baseq2/g_phys.c
	baseq2/g_rerelease.c
	baseq2/g_ptrs.c
	baseq2/g_ptrs_compat_v2.c
	baseq2/g_save.c
	baseq2/g_spawn.c
	baseq2/g_spawnmonster.c
	baseq2/g_svcmds.c
	baseq2/g_target.c
	baseq2/g_trigger.c
	baseq2/g_turret.c
	baseq2/g_utils.c
	baseq2/g_rogue.c
	baseq2/g_sphere.c
	baseq2/g_rogue_items.c
	baseq2/g_nav.c
	baseq2/g_bot.c
	baseq2/g_botchar.c
	baseq2/g_ctf.c
	baseq2/g_q3.c
	baseq2/g_q1.c
	baseq2/g_q1demo.c
	baseq2/g_q3demo.c
	baseq2/g_q1vm.c
	baseq2/g_q1vm_cmds.c
	baseq2/g_q1vm_game.c
	baseq2/g_q1vm_phys.c
	baseq2/g_q1weap.c
	baseq2/g_q3weap.c
	baseq2/g_sp.c
	baseq2/g_ta.c
	baseq2/g_xatrix.c
	baseq2/g_weapon.c
	baseq2/m_actor.c
	baseq2/m_arachnid.c
	baseq2/m_berserk.c
	baseq2/m_boss2.c
	baseq2/m_boss3.c
	baseq2/m_boss31.c
	baseq2/m_boss32.c
	baseq2/m_brain.c
	baseq2/m_carrier.c
	baseq2/m_chick.c
	baseq2/m_fixbot.c
	baseq2/m_flipper.c
	baseq2/m_float.c
	baseq2/m_flyer.c
	baseq2/m_gekk.c
	baseq2/m_gladiator.c
	baseq2/m_guardian.c
	baseq2/m_guncmdr.c
	baseq2/m_gunner.c
	baseq2/m_hover.c
	baseq2/m_infantry.c
	baseq2/m_insane.c
	baseq2/m_medic.c
	baseq2/m_move.c
	baseq2/m_mutant.c
	baseq2/m_parasite.c
	baseq2/m_shambler.c
	baseq2/m_soldier.c
	baseq2/m_stalker.c
	baseq2/m_supertank.c
	baseq2/m_turret.c
	baseq2/m_widow.c
	baseq2/m_widow2.c
	baseq2/m_tank.c
	baseq2/p_client.c
	baseq2/p_hud.c
	baseq2/p_trail.c
	baseq2/p_view.c
	baseq2/p_weapon.c
	baseq2/g_q3bot.c
	common/mdfour.c
)

# Quake III Arena's bot engine, from ioquake3 (GPL v2 or later): botlib, the
# shared code it and the bot AI use, and the bot AI from Quake III's game
# module. They are built against Quake III's own headers (baseq2/q3bot) and
# meet this game only through baseq2/q3bot/q3bot_iface.h: g_q3bot.c on the
# Quake II side, q3bot/game/ai_q2bridge.c on Quake III's.
SET(SRC_BASEQ2_BOTLIB
	baseq2/q3bot/botlib/be_aas_bspq3.c
	baseq2/q3bot/botlib/be_aas_cluster.c
	baseq2/q3bot/botlib/be_aas_debug.c
	baseq2/q3bot/botlib/be_aas_entity.c
	baseq2/q3bot/botlib/be_aas_file.c
	baseq2/q3bot/botlib/be_aas_main.c
	baseq2/q3bot/botlib/be_aas_move.c
	baseq2/q3bot/botlib/be_aas_optimize.c
	baseq2/q3bot/botlib/be_aas_reach.c
	baseq2/q3bot/botlib/be_aas_route.c
	baseq2/q3bot/botlib/be_aas_routealt.c
	baseq2/q3bot/botlib/be_aas_sample.c
	baseq2/q3bot/botlib/be_ai_char.c
	baseq2/q3bot/botlib/be_ai_chat.c
	baseq2/q3bot/botlib/be_ai_gen.c
	baseq2/q3bot/botlib/be_ai_goal.c
	baseq2/q3bot/botlib/be_ai_move.c
	baseq2/q3bot/botlib/be_ai_weap.c
	baseq2/q3bot/botlib/be_ai_weight.c
	baseq2/q3bot/botlib/be_ea.c
	baseq2/q3bot/botlib/be_interface.c
	baseq2/q3bot/botlib/l_crc.c
	baseq2/q3bot/botlib/l_libvar.c
	baseq2/q3bot/botlib/l_log.c
	baseq2/q3bot/botlib/l_memory.c
	baseq2/q3bot/botlib/l_precomp.c
	baseq2/q3bot/botlib/l_script.c
	baseq2/q3bot/botlib/l_struct.c
)

SET(SRC_BASEQ2_Q3BOT
	baseq2/q3bot/qcommon/q_shared.c
	baseq2/q3bot/qcommon/q_math.c
	baseq2/q3bot/game/ai_chat.c
	baseq2/q3bot/game/ai_cmd.c
	baseq2/q3bot/game/ai_dmnet.c
	baseq2/q3bot/game/ai_dmq3.c
	baseq2/q3bot/game/ai_main.c
	baseq2/q3bot/game/ai_q2bridge.c
	baseq2/q3bot/game/ai_team.c
	baseq2/q3bot/game/ai_vcmd.c
)

SET(HEADERS_BASEQ2
	baseq2/g_local.h
	baseq2/g_ptrs.h
	baseq2/m_actor.h
	baseq2/m_berserk.h
	baseq2/m_boss2.h
	baseq2/m_boss31.h
	baseq2/m_boss32.h
	baseq2/m_brain.h
	baseq2/m_carrier.h
	baseq2/m_chick.h
	baseq2/m_flipper.h
	baseq2/m_float.h
	baseq2/m_flyer.h
	baseq2/m_gekk.h
	baseq2/m_gladiator.h
	baseq2/m_gunner.h
	baseq2/m_hover.h
	baseq2/m_infantry.h
	baseq2/m_insane.h
	baseq2/m_medic.h
	baseq2/m_mutant.h
	baseq2/m_parasite.h
	baseq2/m_player.h
	baseq2/m_rider.h
	baseq2/m_soldier.h
	baseq2/m_supertank.h
	baseq2/m_tank.h
)


SET(SRC_CLIENT
	client/arcade.c
	client/ascii.c
	client/console.c
	client/cin.c
	client/crc.c
	client/demo.c
	client/download.c
	client/dynamiclights.c
	client/q3lamps.c
	client/lightedit.c
	client/flowedit.c
	client/levelshot.c
	client/mapfog.c
	client/effects.c
	client/blood_film.c
	client/doom3.c
	client/entities.c
	client/footsteps.c
	client/gtv.c
	client/hud_q3.c
	client/input.c
	client/kexdemo.c
	client/keys.c
	client/locs.c
	client/main.c
	client/newfx.c
#	client/null.c
	client/parse.c
	client/precache.c
	client/predict.c
	client/q1player.c
	client/q3live.c
	client/q3predict.c
	client/q3player.c
	client/q3weapons.c
	common/q3client.c
	client/refresh.c
	client/roq.c
	client/sbar_q1.c
	client/screen.c
	client/tent.c
	client/view.c
	client/ui/demos.c
	client/ui/doom3ui.c
	client/ui/menu.c
	client/ui/playerconfig.c
	client/ui/playermodels.c
	client/ui/q3sp.c
	client/ui/script.c
	client/ui/servers.c
	client/ui/ui.c
	client/sound/dma.c
	client/sound/al.c
	client/sound/reverb.c
	client/sound/steamaudio.c
	client/sound/main.c
	client/sound/mem.c
	client/sound/mix.c
	client/sound/ogg.c
	client/sound/qal/fixed.c
#	client/sound/qal/dynamic.c
)

SET(SRC_CLIENT_HTTP
	client/http.c
)

SET(HEADERS_CLIENT
	client/client.h
	client/q3player.h
	client/ui/ui.h
	client/sound/sound.h
	client/sound/qal/dynamic.h
	client/sound/qal/fixed.h
)

SET(SRC_SERVER
	server/commands.c
	server/entities.c
	server/game.c
	server/init.c
	server/main.c
	server/mvd.c
	server/send.c
	server/user.c
	server/world.c
	server/mvd/client.c
	server/mvd/parse.c
	server/mvd/game.c
	server/save.c
)

SET(HEADERS_SERVER
	server/server.h
)

SET(SRC_COMMON
	common/bsp.c
	common/bsp_d3.c
	common/d3material.c
	common/d3model.c
	common/bsp_q1.c
	common/bsp_q3.c
	common/cmd.c
	common/cmodel.c
	common/common.c
	common/cvar.c
	common/error.c
	common/field.c
	common/fifo.c
	common/files.c
	common/math.c
	common/mdfour.c
	common/msg.c
	common/pmove.c
	common/prompt.c
	common/q3shader.c
	common/sizebuf.c
#	common/tests.c
	common/utils.c
	common/zone.c
	common/net/chan.c
	common/net/net.c
)

SET(HEADERS_COMMON
	common/net/inet_ntop.h
	common/net/inet_pton.h
	common/net/win.h
)

SET(SRC_REFRESH
	refresh/images.c
	refresh/models.c
	refresh/model_iqm.c
	refresh/model_md5.c
	refresh/model_q1.c
	refresh/stb/stb.c
)


SET(SRC_GL
	refresh/gl/draw.c
	refresh/gl/hq2x.c
	refresh/gl/texture.c
	refresh/gl/main.c
	refresh/gl/mesh.c
	refresh/gl/models.c
	refresh/gl/sky.c
	refresh/gl/state.c
	refresh/gl/surf.c
	refresh/gl/tess.c
	refresh/gl/world.c
	refresh/gl/qgl.c
	refresh/gl/legacy.c
	refresh/gl/shader.c
)

SET(HEADERS_GL
	refresh/gl/arbfp.h
	refresh/gl/gl.h
)

SET(SRC_SW
	refresh/sw/aclip.c
	refresh/sw/alias.c
	refresh/sw/bsp.c
	refresh/sw/draw.c
	refresh/sw/edge.c
	refresh/sw/thread.c
	refresh/sw/fog.c
	refresh/sw/image.c
	refresh/sw/light.c
	refresh/sw/main.c
	refresh/sw/misc.c
	refresh/sw/model.c
	refresh/sw/part.c
	refresh/sw/poly.c
	refresh/sw/polyset.c
	refresh/sw/raster.c
	refresh/sw/scan.c
	refresh/sw/sky.c
	refresh/sw/surf.c
)

SET(HEADERS_SW
	refresh/sw/adivtab.h
	refresh/sw/block.h
	refresh/sw/block8.h
	refresh/sw/rand1k.h
	refresh/sw/span.h
	refresh/sw/sw.h
)

SET(SRC_SHARED
	shared/m_flash.c
	shared/shared.c
)

SET(SRC_LINUX
	unix/hunk.c
	unix/system.c
	unix/tty.c
)

SET(SRC_LINUX_CLIENT
	unix/sound.c
	unix/video.c
)

SET(SRC_WINDOWS
	windows/ac.c
	windows/debug.c
	windows/hunk.c
	windows/system.c
)

SET(SRC_WINDOWS_CLIENT
	windows/wave.c
	unix/video.c
)

	#windows/client.c
	#windows/dinput.c
	#windows/dsound.c
	#windows/glimp.c
	#windows/swimp.c
	#windows/wgl.c
	#unix/sdl2/sound.c

SET(HEADERS_WINDOWS
	windows/wgl.h
	windows/glimp.h
	windows/client.h
	windows/threads/threads.h
)

# The D3D12 path tracer (vid_rtx 3) - see refresh/d3d12/ROADMAP.md
SET(SRC_D3D12
	refresh/d3d12/accel.c
	refresh/d3d12/bindings.c
	refresh/d3d12/passes.c
	refresh/d3d12/device.c
	refresh/d3d12/draw.c
	refresh/d3d12/flow.c
	refresh/d3d12/frontend.c
	refresh/d3d12/gpu_timers.c
	refresh/d3d12/main.c
	refresh/d3d12/mipgen.c
	refresh/d3d12/ngx.c
	refresh/d3d12/ngx_dlssg.cpp
	refresh/d3d12/nvapi_rt.c
	refresh/d3d12/reflex_nvapi.c
	refresh/d3d12/shaders.c
	refresh/d3d12/sky.c
	refresh/d3d12/sound_trace.c
	refresh/d3d12/swapchain.c
	refresh/d3d12/textures.c
	refresh/d3d12/world.c
)
SET(HEADERS_D3D12
	refresh/d3d12/accel.h
	refresh/d3d12/bindings.h
	refresh/d3d12/passes.h
	refresh/d3d12/ngx.h
	refresh/d3d12/nvapi_rt.h
	refresh/d3d12/sky.h
	refresh/d3d12/d3d12pt.h
)

SET(SRC_VKPT
	refresh/vkpt/asvgf.c
	refresh/vkpt/bloom.c
	refresh/vkpt/motion_blur.c
	refresh/vkpt/chromatic_aberration.c
	refresh/vkpt/dlssg_hdr.c
	refresh/vkpt/hdr10_present.c
	refresh/vkpt/blood.c
	refresh/vkpt/blood_skin.c
	refresh/vkpt/bsp_mesh.c
	refresh/vkpt/caustics.c
	refresh/vkpt/draw.c
	refresh/vkpt/fog.c
	refresh/vkpt/jobs.c
	refresh/vkpt/cameras.c
	refresh/vkpt/cpu_trace.c
	refresh/vkpt/freecam.c
	refresh/vkpt/main.c
	refresh/vkpt/material.c
	refresh/vkpt/mat_author.c
	refresh/vkpt/matrix.c
	refresh/vkpt/mgpu.c
	refresh/vkpt/models.c
	refresh/vkpt/path_tracer.c
	refresh/vkpt/physical_sky.c
	refresh/vkpt/precomputed_sky.c
	refresh/vkpt/q3stages.c
	refresh/vkpt/q3deform.c
	refresh/vkpt/profiler.c
	refresh/vkpt/ptlas.c
	refresh/vkpt/clusters.c
	refresh/vkpt/shadow_map.c
	refresh/vkpt/sound_trace.c
	refresh/vkpt/textures.c
	refresh/vkpt/tone_mapping.c
	refresh/vkpt/transparency.c
	refresh/vkpt/uniform_buffer.c
	refresh/vkpt/vertex_buffer.c
	refresh/vkpt/vk_util.c
	refresh/vkpt/buddy_allocator.c
	refresh/vkpt/device_memory_allocator.c
	refresh/vkpt/god_rays.c
	refresh/vkpt/hdr_display.c
	refresh/vkpt/conversion.c
	refresh/vkpt/DLSS.c
	refresh/vkpt/DLSSG.cpp
	refresh/vkpt/DLSSNR.c
	refresh/vkpt/flow.c
	refresh/vkpt/fg_present.c
	refresh/vkpt/fg_present.h
	refresh/vkpt/reflex.c
	refresh/vkpt/reflex.h
)

SET(HEADERS_VKPT
	refresh/vkpt/vkpt.h
	refresh/vkpt/blood_skin.h
	refresh/vkpt/jobs.h
	refresh/vkpt/ptlas.h
	refresh/vkpt/clusters.h
	refresh/vkpt/vk_util.h
	refresh/vkpt/buddy_allocator.h
	refresh/vkpt/device_memory_allocator.h
	refresh/vkpt/fog.h
	refresh/vkpt/cameras.h
	refresh/vkpt/material.h
	refresh/vkpt/q3stages.h
	refresh/vkpt/q3deform.h
	refresh/vkpt/physical_sky.h
	refresh/vkpt/precomputed_sky.h
	refresh/vkpt/precomputed_sky_params.h
	refresh/vkpt/conversion.h
	refresh/vkpt/DLSS.h
	refresh/vkpt/DLSSG.h
	refresh/vkpt/dlssg_desc.h
	refresh/vkpt/dlssg_ngx.hpp
)

set(SRC_SHADERS
	refresh/vkpt/shader/animate_materials.comp
	refresh/vkpt/shader/sharc_resolve.comp
	refresh/vkpt/shader/caustic_resolve.comp
	refresh/vkpt/shader/god_rays_filter.comp
	refresh/vkpt/shader/god_rays.comp
	refresh/vkpt/shader/froxel_reservoir.comp
	refresh/vkpt/shader/froxel_spatial.comp
	refresh/vkpt/shader/froxel_scatter.comp
	refresh/vkpt/shader/froxel_integrate.comp
	refresh/vkpt/shader/sky_exposure_bake.comp
	refresh/vkpt/shader/sound_trace.comp
	refresh/vkpt/shader/sound_diffract.comp
	refresh/vkpt/shader/flow_lights.comp
	refresh/vkpt/shader/flow_occupancy.comp
	refresh/vkpt/shader/flow_ambient.comp
	refresh/vkpt/shader/bloom_composite.comp
	refresh/vkpt/shader/bloom_blur.comp
	refresh/vkpt/shader/bloom_downscale.comp
	refresh/vkpt/shader/motion_blur.comp
	refresh/vkpt/shader/chromatic_aberration.comp
	refresh/vkpt/shader/dlssg_hdr.comp
	refresh/vkpt/shader/dlss5_convert.comp
	refresh/vkpt/shader/compositing.comp
	refresh/vkpt/shader/checkerboard_interleave.comp
	refresh/vkpt/shader/reflect_flow.comp
	refresh/vkpt/shader/asvgf_atrous.comp
	refresh/vkpt/shader/asvgf_gradient_atrous.comp
	refresh/vkpt/shader/asvgf_gradient_img.comp
	refresh/vkpt/shader/asvgf_gradient_reproject.comp
	refresh/vkpt/shader/asvgf_lf.comp
	refresh/vkpt/shader/asvgf_taau.comp
	refresh/vkpt/shader/asvgf_temporal.comp
	refresh/vkpt/shader/instance_geometry.comp
	refresh/vkpt/shader/blood_move.comp
	refresh/vkpt/shader/normalize_normal_map.comp
	refresh/vkpt/shader/tone_mapping_histogram.comp
	refresh/vkpt/shader/tone_mapping_curve.comp
    refresh/vkpt/shader/tone_mapping_apply.comp
	refresh/vkpt/shader/physical_sky.comp
	refresh/vkpt/shader/physical_sky_space.comp
	refresh/vkpt/shader/shadow_map.vert
	refresh/vkpt/shader/sky_buffer_resolve.comp
	refresh/vkpt/shader/stretch_pic.frag
	refresh/vkpt/shader/stretch_pic.vert
	refresh/vkpt/shader/final_blit_lanczos.frag
	refresh/vkpt/shader/film_grain.frag
	refresh/vkpt/shader/crt.frag
	refresh/vkpt/shader/crt_downsample.comp
	refresh/vkpt/shader/final_blit.vert
)

set(SRC_RT_SHADERS
	refresh/vkpt/shader/primary_rays.rgen
	refresh/vkpt/shader/direct_lighting.rgen
	refresh/vkpt/shader/indirect_lighting.rgen
	refresh/vkpt/shader/sharc_update.rgen
	refresh/vkpt/shader/caustic_photons.rgen
	refresh/vkpt/shader/restir_gi.rgen
	refresh/vkpt/shader/path_tracer.rchit
	refresh/vkpt/shader/path_tracer.rmiss
	refresh/vkpt/shader/path_tracer_masked.rahit
	refresh/vkpt/shader/path_tracer_particle.rahit
	refresh/vkpt/shader/path_tracer_sprite.rahit
	refresh/vkpt/shader/path_tracer_beam.rahit
	refresh/vkpt/shader/path_tracer_beam.rint
	refresh/vkpt/shader/path_tracer_explosion.rahit
	refresh/vkpt/shader/reflect_refract.rgen
)

# Only build shaders in 64-bit builds, because the client
# is also only built for 64-bit systems.
IF(IS_64_BIT)
    include(../cmake/compileShaders.cmake)

    foreach(s ${SRC_RT_SHADERS})
        get_filename_component(shader_name ${s} NAME)
        get_filename_component(shader_ext ${s} EXT)
        compile_shader(SOURCE_FILE ${s} OUTPUT_FILE_LIST shader_bytecode OUTPUT_FILE_NAME "${shader_name}.pipeline")
        if (shader_ext STREQUAL ".rgen")
            compile_shader(SOURCE_FILE ${s} OUTPUT_FILE_LIST shader_bytecode OUTPUT_FILE_NAME "${shader_name}.query" DEFINES "-DKHR_RAY_QUERY" STAGE "comp")
        endif()
    endforeach()

    foreach(s ${SRC_SHADERS})
        compile_shader(SOURCE_FILE ${s} OUTPUT_FILE_LIST shader_bytecode)
    endforeach()
    # Vulkan only, so not in SRC_SHADERS (which D3D12 translates too): the HDR10
    # swapchain encode (hdr10_present.c), with a descriptor set of its own
    compile_shader(SOURCE_FILE refresh/vkpt/shader/hdr10_present.comp OUTPUT_FILE_LIST shader_bytecode)

    add_custom_target(shaders DEPENDS ${shader_bytecode})

    # REPACK baseq2/shaders.pkz FROM THE SHADERS JUST BUILT, ON EVERY BUILD.
    #
    # The engine loads bytecode by the path "shader_vkpt/<name>.spv"
    # (src/refresh/vkpt/main.c), and that path resolves out of EITHER the loose
    # baseq2/shader_vkpt directory a build produces OR baseq2/shaders.pkz. So a
    # stale pkz does not sit harmlessly beside a fresh build - it shadows it,
    # and the game can run bytecode that no longer matches the source.
    #
    # That is not hypothetical: the pkz shipped in this tree was built in 2020.
    # It still carried the pre-1.7 ray tracing names (*.rgen.khr.spv,
    # *.rgen.nv.spv) which nothing loads any more, and it had none of the froxel
    # or fog shaders at all.
    #
    # It went stale because the only thing that ever rebuilt it was
    # setup/package_shaders.cmake, which runs at INSTALL time on the Linux
    # packaging path only - never on a normal build, and never on Windows. That
    # script also used "7za a", which APPENDS to an existing archive, so entries
    # deleted from the source tree survived every repack.
    #
    # Hence: delete first, then create, as part of the ordinary build. Written
    # with cmake -E rather than 7za so it needs no external tool and behaves the
    # same on every platform. "remove -f" rather than "rm -f" because
    # cmake_minimum_required here is 3.9 and "rm" only arrived in 3.17.
    add_custom_command(TARGET shaders POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E remove -f "${CMAKE_SOURCE_DIR}/baseq2/shaders.pkz"
        COMMAND ${CMAKE_COMMAND} -E tar "cf" "${CMAKE_SOURCE_DIR}/baseq2/shaders.pkz" --format=zip -- "shader_vkpt"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/baseq2"
        COMMENT "Packing baseq2/shaders.pkz from baseq2/shader_vkpt"
        VERBATIM)

    if(TARGET glslangValidator)
        add_dependencies(shaders glslangValidator)
    endif()
ENDIF()

# Embed version number
ADD_DEFINITIONS(-DVERSION_MAJOR=${Q2RTX_VERSION_MAJOR})
ADD_DEFINITIONS(-DVERSION_MINOR=${Q2RTX_VERSION_MINOR})
ADD_DEFINITIONS(-DVERSION_POINT=${Q2RTX_VERSION_POINT})
ADD_DEFINITIONS(-DVERSION_SHA=${Q2RTX_VERSION_SHA})
ADD_DEFINITIONS(-DVERSION_BRANCH=${Q2RTX_VERSION_BRANCH})

# The Overdrive version shown in the console, log and crash reports. Generated
# on every build (see cmake/mod_version.cmake) - VERSION_SHA above is only
# read at configure time and goes stale in an IDE that just rebuilds.
find_package(Git QUIET)
set(MOD_VERSION_DIR ${CMAKE_CURRENT_BINARY_DIR}/mod_version)
add_custom_target(mod_version
    COMMAND ${CMAKE_COMMAND}
        -DGIT_EXECUTABLE=${GIT_EXECUTABLE}
        -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
        -DOUTPUT_FILE=${MOD_VERSION_DIR}/mod_version.h
        -P ${CMAKE_SOURCE_DIR}/cmake/mod_version.cmake
    BYPRODUCTS ${MOD_VERSION_DIR}/mod_version.h
    COMMENT "Updating mod_version.h"
    VERBATIM)
include_directories(${MOD_VERSION_DIR})

ADD_DEFINITIONS(-DHAVE_CONFIG_H=1 -DCURL_STATICLIB -DAL_LIBTYPE_STATIC)

IF(WIN32)
	ADD_DEFINITIONS(-D_CRT_SECURE_NO_WARNINGS)
ENDIF()

add_compile_definitions($<$<CONFIG:Debug>:USE_DEBUG>)

if(NOT WIN32)
    add_compile_definitions(_GNU_SOURCE)
endif()

# Check whether compiler supports 'flagstr', and if so, set ${flagvar} to that value
function(CCompilerFlagString flagvar flagstr)
    CHECK_C_COMPILER_FLAG("${flagstr}" ${flagvar}_FOUND)
    if(${flagvar}_FOUND)
        set(${flagvar} "${flagstr}" PARENT_SCOPE)
    endif()
endfunction()
# Check whether compiler supports 'flagstr', and if so, append that value to ${flagvar}
function(CCompilerFlagStringAppend flagvar flagstr)
    string(TOUPPER "${flagstr}" auto_flag_var)
    string(REGEX REPLACE "[^A-Z0-9]" "_" auto_flag_var "${auto_flag_var}")
    CCompilerFlagString (C_${auto_flag_var} "${flagstr}")
    if(NOT "${C_${auto_flag_var}}" EQUAL "")
        set(${flagvar} "${${flagvar}} ${C_${auto_flag_var}} " PARENT_SCOPE)
    endif()
endfunction()

if(NOT MSVC)
    CCompilerFlagStringAppend(CMAKE_C_FLAGS "-fsigned-char")
    CCompilerFlagStringAppend(CMAKE_C_FLAGS "-Wall")
    CCompilerFlagStringAppend(CMAKE_C_FLAGS "-Wpointer-arith")
    CCompilerFlagStringAppend(CMAKE_C_FLAGS "-Wformat-security")
    CCompilerFlagStringAppend(CMAKE_C_FLAGS "-Werror=vla")
    CCompilerFlagStringAppend(CMAKE_C_FLAGS "-Wstrict-prototypes")
    # CCompilerFlagString(WARN_MISSING_PROTOTYPES "-Wmissing-prototypes")
endif()

ADD_LIBRARY(baseq2 SHARED ${SRC_BASEQ2} ${SRC_BASEQ2_BOTLIB} ${SRC_BASEQ2_Q3BOT} ${HEADERS_BASEQ2} ${SRC_SHARED})
# botlib is built as ioquake3 builds it (code/botlib: -DBOTLIB)
set_source_files_properties(${SRC_BASEQ2_BOTLIB} PROPERTIES COMPILE_DEFINITIONS BOTLIB)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    # Workaround for GCC 10 linking shared libgcc by default
    target_link_options(baseq2 PRIVATE "-static-libgcc")
endif()

IF(WIN32)
    IF(IS_64_BIT)
        ADD_EXECUTABLE(client WIN32 
            ${SRC_CLIENT} ${HEADERS_CLIENT} 
            ${SRC_COMMON} ${HEADERS_COMMON} 
            ${SRC_REFRESH} ${SRC_SHADERS} 
            ${SRC_SHARED} 
            ${SRC_WINDOWS} ${SRC_WINDOWS_CLIENT} ${HEADERS_WINDOWS}
            ${SRC_SERVER} ${HEADERS_SERVER}
            windows/res/q2rtx.rc
         )
    ENDIF()
    ADD_EXECUTABLE(server 
        ${SRC_COMMON} ${HEADERS_COMMON} 
        ${SRC_SHARED} 
        ${SRC_WINDOWS} ${HEADERS_WINDOWS}
        ${SRC_SERVER} ${HEADERS_SERVER}
        server/ac.c
        client/null.c
        windows/res/q2rtxded.rc
     )
ELSE()
    IF(IS_64_BIT)
        ADD_EXECUTABLE(client
            ${SRC_CLIENT} ${HEADERS_CLIENT} 
            ${SRC_COMMON} ${HEADERS_COMMON} 
            ${SRC_REFRESH} ${SRC_SHADERS} 
            ${SRC_SHARED} 
            ${SRC_LINUX} ${SRC_LINUX_CLIENT}
            ${SRC_SERVER} ${HEADERS_SERVER}
        )
    ENDIF()
    ADD_EXECUTABLE(server
        ${SRC_COMMON} ${HEADERS_COMMON} 
        ${SRC_SHARED} 
        ${SRC_LINUX}
        ${SRC_SERVER} ${HEADERS_SERVER}
        server/ac.c
        client/null.c
    )
ENDIF()

add_dependencies(server mod_version)
IF (TARGET client)
    add_dependencies(client mod_version)
ENDIF()

TARGET_COMPILE_DEFINITIONS(server PRIVATE USE_SERVER=1)
target_compile_options(server PRIVATE "${WARN_MISSING_PROTOTYPES}")

IF (TARGET client)
    TARGET_COMPILE_DEFINITIONS(client PRIVATE USE_CLIENT=1 USE_FIXED_LIBAL=1 USE_SDL=1)
    target_compile_options(client PRIVATE "${WARN_MISSING_PROTOTYPES}")

    IF(CONFIG_USE_CURL)
        TARGET_SOURCES(client PRIVATE ${SRC_CLIENT_HTTP})
        TARGET_COMPILE_DEFINITIONS(client PRIVATE USE_CURL=1)
        TARGET_LINK_LIBRARIES(client libcurl)
    ENDIF()

    add_dependencies(client shaders)

    IF (CONFIG_GL_RENDERER)
        TARGET_SOURCES(client PRIVATE ${SRC_GL} ${HEADERS_GL})
        TARGET_COMPILE_DEFINITIONS(client PRIVATE REF_GL=1 USE_REF=1)
    ENDIF()

    IF (CONFIG_SOFT_RENDERER)
        TARGET_SOURCES(client PRIVATE ${SRC_SW} ${HEADERS_SW})
        TARGET_COMPILE_DEFINITIONS(client PRIVATE REF_SOFT=1)
    ENDIF()

    IF (CONFIG_VKPT_RENDERER)
        TARGET_SOURCES(client PRIVATE ${SRC_VKPT} ${HEADERS_VKPT})
        TARGET_INCLUDE_DIRECTORIES(client PRIVATE ${CMAKE_SOURCE_DIR}/extern/Vulkan-Headers/include)
        LINK_DIRECTORIES(client PRIVATE ${CMAKE_SOURCE_DIR})
        TARGET_COMPILE_DEFINITIONS(client PRIVATE REF_VKPT=1 USE_REF=1)
        IF (CONFIG_VKPT_ENABLE_DEVICE_GROUPS)
            TARGET_COMPILE_DEFINITIONS(client PRIVATE VKPT_DEVICE_GROUPS)
        ENDIF()
        if (CONFIG_VKPT_ENABLE_IMAGE_DUMPS)
            TARGET_COMPILE_DEFINITIONS(client PRIVATE VKPT_IMAGE_DUMPS)
        ENDIF()
        IF (WIN32)
        TARGET_LINK_LIBRARIES(client vulkan-1)
        ELSE ()
        TARGET_LINK_LIBRARIES(client vulkan)
        ENDIF()
    ENDIF()

    # THE D3D12 PATH TRACER (vid_rtx 3). Its frontend is vkpt's, so it needs the
    # Vulkan renderer built too. d3d12.dll and dxgi.dll are loaded at run time,
    # not linked; the Agility SDK runtime is staged in D3D12/ next to the exe.
    IF (CONFIG_D3D12_RENDERER)
        set(D3D12_VULKAN_SDK "$ENV{VULKAN_SDK}" CACHE PATH
            "Vulkan SDK whose SPIRV-Cross (spirv-cross-c-shared) and DXC (dxcompiler.dll) spv2dxil uses")
        IF (NOT WIN32 OR NOT CONFIG_VKPT_RENDERER)
            message(FATAL_ERROR "CONFIG_D3D12_RENDERER needs Windows and CONFIG_VKPT_RENDERER")
        ENDIF()
        IF (NOT EXISTS "${CMAKE_SOURCE_DIR}/extern/agility-sdk/include/d3d12.h")
            message(FATAL_ERROR "CONFIG_D3D12_RENDERER: no Agility SDK headers - run setup/fetch_agility_sdk.py")
        ENDIF()
        IF (NOT EXISTS "${D3D12_VULKAN_SDK}/Lib/spirv-cross-c-shared.lib" OR
            NOT EXISTS "${D3D12_VULKAN_SDK}/Bin/spirv-cross-c-shared.dll" OR
            NOT EXISTS "${D3D12_VULKAN_SDK}/Bin/dxcompiler.dll")
            message(FATAL_ERROR "CONFIG_D3D12_RENDERER: D3D12_VULKAN_SDK (${D3D12_VULKAN_SDK}) has no "
                "spirv-cross-c-shared or dxcompiler.dll - set it to a Vulkan SDK, or turn the option off")
        ENDIF()

        # the shader translator, a build tool
        ADD_EXECUTABLE(spv2dxil refresh/d3d12/spv2dxil/spv2dxil.cpp)
        target_compile_features(spv2dxil PRIVATE cxx_std_17)
        target_include_directories(spv2dxil PRIVATE "${D3D12_VULKAN_SDK}/Include")
        target_link_libraries(spv2dxil PRIVATE "${D3D12_VULKAN_SDK}/Lib/spirv-cross-c-shared.lib")
        set_target_properties(spv2dxil PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools")
        add_custom_command(TARGET spv2dxil POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${D3D12_VULKAN_SDK}/Bin/spirv-cross-c-shared.dll" "$<TARGET_FILE_DIR:spv2dxil>")

        include(../cmake/compileShadersD3D12.cmake)
        set(d3d12_dxil)
        foreach(s ${SRC_RT_SHADERS})
            get_filename_component(shader_name ${s} NAME)
            get_filename_component(shader_ext ${s} EXT)
            if (shader_ext STREQUAL ".rgen")
                compile_shader_d3d12(SOURCE_FILE ${s} OUTPUT_FILE_LIST d3d12_dxil
                    OUTPUT_FILE_NAME "${shader_name}.query" DEFINES "-DKHR_RAY_QUERY" STAGE "comp")
            endif()
        endforeach()
        foreach(s ${SRC_SHADERS})
            compile_shader_d3d12(SOURCE_FILE ${s} OUTPUT_FILE_LIST d3d12_dxil)
        endforeach()
        # the D3D12 renderer's own, against vkpt's shader headers: motion blur's and
        # chromatic aberration's copy back (postfx_copy.comp says why it is a pass)
        compile_shader_d3d12(SOURCE_FILE refresh/d3d12/shader/postfx_copy.comp OUTPUT_FILE_LIST d3d12_dxil
            INCLUDES "-I${CMAKE_CURRENT_SOURCE_DIR}/refresh/vkpt/shader")
        # the specialization variants vkpt makes at pipeline creation
        # (path_tracer.c, asvgf.c, tone_mapping.c, draw.c); the default
        # values are the base files above
        compile_shader_d3d12_variant(BASE_NAME primary_rays.rgen.query      SPEC 1=1     OUTPUT_FILE_LIST d3d12_dxil) # flow split
        # the flow pass: frozen, as with its ray queries specialized away DXC's
        # validator fails the #define route ("Flags must match usage")
        compile_shader_d3d12_variant(BASE_NAME primary_rays.rgen.query      SPEC 1=2 FREEZE OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME reflect_refract.rgen.query   SPEC 0=1     OUTPUT_FILE_LIST d3d12_dxil) # 2nd bounce
        compile_shader_d3d12_variant(BASE_NAME reflect_refract.rgen.query   SPEC 1=0     OUTPUT_FILE_LIST d3d12_dxil) # 1st, no flow
        compile_shader_d3d12_variant(BASE_NAME reflect_refract.rgen.query   SPEC 0=1 1=0 OUTPUT_FILE_LIST d3d12_dxil) # 2nd, no flow
        compile_shader_d3d12_variant(BASE_NAME direct_lighting.rgen.query   SPEC 0=1     OUTPUT_FILE_LIST d3d12_dxil) # caustics
        compile_shader_d3d12_variant(BASE_NAME direct_lighting.rgen.query   SPEC 0=2     OUTPUT_FILE_LIST d3d12_dxil) # + photon grid
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 0=1     OUTPUT_FILE_LIST d3d12_dxil) # 2nd bounce
        # the SER A/B (pt_ser): indirect lighting as ray generation shaders, without
        # the reorder (1st bounce, 2nd) and with it
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query           ENTRY raygen OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 0=1  ENTRY raygen OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query           ENTRY ser    OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 0=1  ENTRY ser    OUTPUT_FILE_LIST d3d12_dxil)
        # pt_ser 3: the reorder before the hit's triangle is fetched (spec_ser_early)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 1=1      ENTRY ser OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 0=1 1=1  ENTRY ser OUTPUT_FILE_LIST d3d12_dxil)
        # pt_ser 4: ...keyed by the hit's cluster instead of its material (spec_ser_early 2)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 1=2      ENTRY ser OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 0=1 1=2  ENTRY ser OUTPUT_FILE_LIST d3d12_dxil)
        # pt_q3_shaders: each pass with Quake III code in it again with spec_q3 (7) = 0,
        # the code compiled out (passes.c's q2_shader, world.c's pass sets; main.c's
        # update_q3_shaders) - every variant above that has any, and the bases
        compile_shader_d3d12_variant(BASE_NAME primary_rays.rgen.query      SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME primary_rays.rgen.query      SPEC 1=1 7=0         OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME primary_rays.rgen.query      SPEC 1=2 7=0 FREEZE  OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME reflect_refract.rgen.query   SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME reflect_refract.rgen.query   SPEC 0=1 7=0         OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME reflect_refract.rgen.query   SPEC 1=0 7=0         OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME reflect_refract.rgen.query   SPEC 0=1 1=0 7=0     OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME direct_lighting.rgen.query   SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME direct_lighting.rgen.query   SPEC 0=1 7=0         OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME direct_lighting.rgen.query   SPEC 0=2 7=0         OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 0=1 7=0         OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 7=0         ENTRY raygen OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 0=1 7=0     ENTRY raygen OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 7=0         ENTRY ser    OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 0=1 7=0     ENTRY ser    OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 1=1 7=0     ENTRY ser    OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 0=1 1=1 7=0 ENTRY ser    OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 1=2 7=0     ENTRY ser    OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME indirect_lighting.rgen.query SPEC 0=1 1=2 7=0 ENTRY ser    OUTPUT_FILE_LIST d3d12_dxil)
        # pt_q3_program_pass (global_ubo.h's spec_q3_program_pass, 6): the primary rays with the
        # Quake III code in as two passes - all but the programs at 128 registers, then the
        # tiles with a program surface alone (passes.c) - and the same with the Flow split
        compile_shader_d3d12_variant(BASE_NAME primary_rays.rgen.query      SPEC 6=1             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME primary_rays.rgen.query      SPEC 6=2             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME primary_rays.rgen.query      SPEC 1=1 6=1         OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME primary_rays.rgen.query      SPEC 1=1 6=2         OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME restir_gi.rgen.query         SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME sharc_update.rgen.query      SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME caustic_photons.rgen.query   SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME god_rays.comp                SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME god_rays_filter.comp         SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME froxel_reservoir.comp        SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME froxel_spatial.comp          SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME froxel_scatter.comp          SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME flow_ambient.comp            SPEC 7=0             OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME asvgf_atrous.comp            SPEC 0=1     OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME asvgf_atrous.comp            SPEC 0=2     OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME asvgf_atrous.comp            SPEC 0=3     OUTPUT_FILE_LIST d3d12_dxil)
        compile_shader_d3d12_variant(BASE_NAME tone_mapping_apply.comp      SPEC 0=1     OUTPUT_FILE_LIST d3d12_dxil) # HDR
        compile_shader_d3d12_variant(BASE_NAME stretch_pic.frag             SPEC 0=1     OUTPUT_FILE_LIST d3d12_dxil) # HDR
        add_custom_target(shaders_d3d12 DEPENDS ${d3d12_dxil})
        if(TARGET glslangValidator)
            add_dependencies(shaders_d3d12 glslangValidator)
        endif()
        add_dependencies(client shaders_d3d12)

        TARGET_SOURCES(client PRIVATE ${SRC_D3D12} ${HEADERS_D3D12})
        # the Agility SDK's d3d12.h for these files only: the rest of the
        # client keeps the Windows SDK's
        set_source_files_properties(${SRC_D3D12} PROPERTIES
            INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/extern/agility-sdk/include")
        TARGET_COMPILE_DEFINITIONS(client PRIVATE REF_D3D12=1)
    ENDIF()

    # Steam Audio (sound/steamaudio.c): headers only, phonon.dll is loaded at run time
    IF (EXISTS "${CMAKE_SOURCE_DIR}/extern/steamaudio/include/phonon.h")
        TARGET_INCLUDE_DIRECTORIES(client PRIVATE "${CMAKE_SOURCE_DIR}/extern/steamaudio/include")
        TARGET_COMPILE_DEFINITIONS(client PRIVATE USE_STEAMAUDIO=1)
    ENDIF()

    # NVIDIA Flow (refresh/vkpt/flow.c): headers only, staged by setup/build_flow.py
    # along with nvflow.dll and nvflowext.dll, which are loaded at run time.
    # Windows only: build_flow.py builds no Linux libraries, so flow.c's Linux
    # path has never run.
    IF (CONFIG_VKPT_RENDERER AND WIN32 AND EXISTS "${CMAKE_SOURCE_DIR}/extern/flow/include/nvflowext/NvFlowExt.h")
        TARGET_INCLUDE_DIRECTORIES(client PRIVATE
            "${CMAKE_SOURCE_DIR}/extern/flow/include/nvflow"
            "${CMAKE_SOURCE_DIR}/extern/flow/include/nvflowext")
        TARGET_COMPILE_DEFINITIONS(client PRIVATE USE_FLOW=1)
    ENDIF()

    TARGET_LINK_LIBRARIES(client stb)
    TARGET_LINK_LIBRARIES(client tinyobjloader)
	TARGET_LINK_LIBRARIES(client OpenAL)
    TARGET_LINK_LIBRARIES(client theoradec)
    TARGET_LINK_LIBRARIES(client vorbis)
ENDIF()

SOURCE_GROUP("baseq2\\sources" FILES ${SRC_BASEQ2})
SOURCE_GROUP("baseq2\\headers" FILES ${HEADERS_BASEQ2})
SOURCE_GROUP("client\\sources" FILES ${SRC_CLIENT})
SOURCE_GROUP("client\\headers" FILES ${HEADERS_CLIENT})
SOURCE_GROUP("server\\sources" FILES ${SRC_SERVER})
SOURCE_GROUP("server\\headers" FILES ${HEADERS_SERVER})
SOURCE_GROUP("common\\sources" FILES ${SRC_COMMON})
SOURCE_GROUP("common\\headers" FILES ${HEADERS_COMMON})
SOURCE_GROUP("refresh\\sources" FILES ${SRC_REFRESH} ${SRC_VKPT})
SOURCE_GROUP("refresh\\headers" FILES ${HEADERS_VKPT})
SOURCE_GROUP("refresh\\shaders" FILES ${SRC_SHADERS})
SOURCE_GROUP("shared\\sources" FILES ${SRC_SHARED})
SOURCE_GROUP("windows\\sources" FILES ${SRC_WINDOWS})
SOURCE_GROUP("windows\\headers" FILES ${HEADERS_WINDOWS})

IF (WIN32)
    IF(TARGET client)
        TARGET_INCLUDE_DIRECTORIES(client PRIVATE ../VC/inc)
        TARGET_LINK_LIBRARIES(client winmm ws2_32)
        SET_TARGET_PROPERTIES(client PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
        # macro redefinition, deprecation
        TARGET_COMPILE_OPTIONS(client PRIVATE /wd4005 /wd4996)
    ENDIF()

    TARGET_INCLUDE_DIRECTORIES(server PRIVATE ../VC/inc)
    TARGET_INCLUDE_DIRECTORIES(baseq2 PRIVATE ../VC/inc)
    TARGET_SOURCES(baseq2 PRIVATE windows/res/baseq2.rc)

    TARGET_LINK_LIBRARIES(server winmm ws2_32)

    SET_TARGET_PROPERTIES(server PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    # macro redefinition, deprecation
    TARGET_COMPILE_OPTIONS(server PRIVATE /wd4005 /wd4996)
    TARGET_COMPILE_OPTIONS(baseq2 PRIVATE /wd4005 /wd4996)
ENDIF()

# DLSS on every platform: the SDK ships a Linux NGX library and runtimes too
# (libnvidia-ngx-dlss*.so), and DLSS.c has no build without the SDK. DLSS 5
# (nvngx_dlssnr.dll) only exists on Windows; elsewhere DLSSNR.c leaves it off.
#
# THE PATH TRACER NEEDS THE SDK (GitHub #62). vkpt/DLSS.h includes the NGX
# headers unconditionally and eleven vkpt/d3d12 files include it, so neither
# CONFIG_USE_DLSS=OFF nor a missing DLSS_SDK2_PATH gives a DLSS-free build of
# it - the compile just failed on missing nvsdk_ngx headers after a warning
# that promised "no DLSS". A GPU without DLSS needs nothing special at build
# time: DLSSPublishAvailability finds no DLSS at startup and the menu hides
# every DLSS row. So stop at configure with what to do instead. Only builds
# without the path tracer (the Win32 server: CONFIG_VKPT_RENDERER=OFF) go on
# without DLSS.
IF(TARGET client AND CONFIG_VKPT_RENDERER)
	if(NOT CONFIG_USE_DLSS)
		message(FATAL_ERROR
			"CONFIG_USE_DLSS=OFF cannot build the path tracer: its sources need the "
			"NVIDIA DLSS SDK's headers. You do not need to turn DLSS off for a GPU "
			"without DLSS - the game checks at startup and hides DLSS when the GPU "
			"has none. Configure with -DCONFIG_USE_DLSS=ON and DLSS_SDK2_PATH set "
			"(see below), or leave the path tracer out with -DCONFIG_VKPT_RENDERER=OFF.")
	elseif(NOT DEFINED ENV{DLSS_SDK2_PATH})
		message(FATAL_ERROR
			"DLSS_SDK2_PATH is not set. The path tracer needs the NVIDIA DLSS SDK's "
			"headers to build, even for a GPU without DLSS (the game hides DLSS at "
			"startup when the GPU has none). The SDK is a free download:\n"
			"  git clone https://github.com/NVIDIA/DLSS <folder>\n"
			"then set the DLSS_SDK2_PATH environment variable to <folder> and run "
			"cmake again. (CI does this automatically; see .github/workflows/build.yml.)")
	elseif(NOT EXISTS "$ENV{DLSS_SDK2_PATH}/include/nvsdk_ngx.h")
		message(FATAL_ERROR
			"DLSS_SDK2_PATH is $ENV{DLSS_SDK2_PATH}, which has no include/nvsdk_ngx.h. "
			"Point it at a clone of https://github.com/NVIDIA/DLSS (the folder that "
			"holds include/ and lib/) and run cmake again.")
	endif()
ENDIF()

IF(TARGET client)
	if(CONFIG_USE_DLSS)
		message(STATUS "${CMAKE_BUILD_TYPE} Q2RTX BUILD")

		if (DEFINED ENV{DLSS_SDK2_PATH})
			message(STATUS "Q2RTX_WITH_NVIDIA_DLSS enabled")
			add_definitions(-DRG_USE_NVIDIA_DLSS)
			message(STATUS "Found DLSS SDK: $ENV{DLSS_SDK2_PATH}")
			target_include_directories(client PRIVATE "$ENV{DLSS_SDK2_PATH}/include")
			if (WIN32)
				add_definitions(-DNV_WINDOWS)

				# DLSS 5 needs nothing extra: DLSSNR.c reaches nvngx_dlssnr.dll through the
				# driver's NGX core, like the other DLSS features (no forwarder DLL since 2026-11).

				if (CMAKE_BUILD_TYPE STREQUAL "Debug")
					target_link_libraries(client "$ENV{DLSS_SDK2_PATH}/lib/Windows_x86_64/x64/nvsdk_ngx_s_dbg.lib")
				else()
					target_link_libraries(client "$ENV{DLSS_SDK2_PATH}/lib/Windows_x86_64/x64/nvsdk_ngx_s.lib")
				endif()
			else()
				target_link_libraries(client "$ENV{DLSS_SDK2_PATH}/lib/Linux_x86_64/libnvsdk_ngx.a")
				target_link_libraries(client ${CMAKE_DL_LIBS})
			endif()
		else()
			message(WARNING
				"DLSS_SDK2_PATH is not set, so this build will have no DLSS. "
				"Clone https://github.com/NVIDIA/DLSS and point DLSS_SDK2_PATH at it "
				"to enable it. (CI does this automatically; see .github/workflows/build.yml.)")
			set(CONFIG_USE_DLSS OFF)
		endif()
	endif()
ENDIF()

TARGET_INCLUDE_DIRECTORIES(baseq2 PRIVATE ../inc)

IF(TARGET client)
    TARGET_INCLUDE_DIRECTORIES(client PRIVATE ../inc)
    TARGET_INCLUDE_DIRECTORIES(client PRIVATE "${ZLIB_INCLUDE_DIRS}")
ENDIF()

TARGET_INCLUDE_DIRECTORIES(server PRIVATE ../inc)
TARGET_INCLUDE_DIRECTORIES(server PRIVATE "${ZLIB_INCLUDE_DIRS}")

# Use dynamic zlib for steam runtime
if (CONFIG_LINUX_STEAM_RUNTIME_SUPPORT)
    IF(TARGET client)
        TARGET_LINK_LIBRARIES(client SDL2main SDL2-static z)
    ENDIF()
    TARGET_LINK_LIBRARIES(server z)
else()
    IF(TARGET client)
        TARGET_LINK_LIBRARIES(client SDL2main SDL2-static zlibstatic)
    ENDIF()
    TARGET_LINK_LIBRARIES(server zlibstatic)
endif()

IF(UNIX)
    TARGET_LINK_LIBRARIES(server dl rt m pthread)
ENDIF()

IF(TARGET client)
    SET_TARGET_PROPERTIES(client
        PROPERTIES
        OUTPUT_NAME "q2rtx"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_SOURCE_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_SOURCE_DIR}"
        DEBUG_POSTFIX ""
    )
ENDIF()

SET_TARGET_PROPERTIES(server
    PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_SOURCE_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_SOURCE_DIR}"
    DEBUG_POSTFIX ""
)

IF (IS_64_BIT)
    SET_TARGET_PROPERTIES(server PROPERTIES OUTPUT_NAME "q2rtxded")
ELSE()
    SET_TARGET_PROPERTIES(server PROPERTIES OUTPUT_NAME "q2rtxded-x86")
ENDIF()

# specify both LIBRARY and RUNTIME because one works only on Windows and another works only on Linux

SET_TARGET_PROPERTIES(baseq2
    PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/baseq2"
    LIBRARY_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/baseq2"
    LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/baseq2"
    LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_SOURCE_DIR}/baseq2"
    LIBRARY_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_SOURCE_DIR}/baseq2"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/baseq2"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/baseq2"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/baseq2"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_SOURCE_DIR}/baseq2"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_SOURCE_DIR}/baseq2"
    PREFIX ""
    DEBUG_POSTFIX ""
)

IF(IS_64_BIT)
	IF(CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
		SET_TARGET_PROPERTIES(baseq2
			PROPERTIES
			LIBRARY_OUTPUT_NAME "gameaarch64"
			RUNTIME_OUTPUT_NAME "gameaarch64"
		)
	ELSEIF(CMAKE_SYSTEM_PROCESSOR STREQUAL "ppc64le")
		SET_TARGET_PROPERTIES(baseq2
			PROPERTIES
			LIBRARY_OUTPUT_NAME "gameppc64le"
			RUNTIME_OUTPUT_NAME "gameppc64le"
                )
	ELSE()
		SET_TARGET_PROPERTIES(baseq2
			PROPERTIES
			LIBRARY_OUTPUT_NAME "gamex86_64"
			RUNTIME_OUTPUT_NAME "gamex86_64"
		)
	ENDIF()
ELSE()
    SET_TARGET_PROPERTIES(baseq2
        PROPERTIES
        LIBRARY_OUTPUT_NAME "gamex86"
        RUNTIME_OUTPUT_NAME "gamex86"
    )
ENDIF()

IF(CONFIG_LINUX_PACKAGING_SUPPORT)
    # Put the real game binary in /usr/share so we can have a wrapper in /usr/bin
    IF(TARGET client)
        INSTALL(TARGETS client DESTINATION share/quake2rtx/bin COMPONENT shareware)
    ENDIF()
    INSTALL(TARGETS server DESTINATION games COMPONENT shareware)

    IF(NOT CONFIG_LINUX_PACKAGING_SKIP_PKZ)
	    # Compress NVIDIA custom content
	    INSTALL(CODE "set(SOURCE \"${CMAKE_SOURCE_DIR}\")"
	        SCRIPT "${CMAKE_SOURCE_DIR}/setup/package_media.cmake"
	        SCRIPT "${CMAKE_SOURCE_DIR}/setup/package_shaders.cmake"
	        COMPONENT shareware)
	ENDIF()
    INSTALL(TARGETS baseq2 DESTINATION share/quake2rtx/baseq2 COMPONENT shareware)

    # Package data files, including the shareware pak0 for demo levels
    set (SHAREWARE_DATA_FILES_LIST
        "${CMAKE_SOURCE_DIR}/baseq2/q2rtx_media.pkz"
        "${CMAKE_SOURCE_DIR}/baseq2/shaders.pkz"
        "${CMAKE_SOURCE_DIR}/baseq2/blue_noise.pkz"
        "${CMAKE_SOURCE_DIR}/baseq2/shareware/pak0.pak"
    )
    INSTALL(FILES
        ${SHAREWARE_DATA_FILES_LIST}
        DESTINATION share/quake2rtx/baseq2
        COMPONENT shareware)

    # The rerelease game dir's own media - the Q2RTX overrides texture set and
    # the MD5 PBR maps, built by setup/package_media.cmake above.
    INSTALL(FILES
        "${CMAKE_SOURCE_DIR}/rerelease/q2rtx_media.pkz"
        DESTINATION share/quake2rtx/rerelease
        COMPONENT shareware)

    # Package shareware player model
    INSTALL(DIRECTORY
        "${CMAKE_SOURCE_DIR}/baseq2/shareware/players"
        DESTINATION share/quake2rtx/baseq2
        COMPONENT shareware)

    # Package the legal and info files
    INSTALL(FILES
        "${CMAKE_SOURCE_DIR}/license.txt"
        "${CMAKE_SOURCE_DIR}/notice.txt"
        "${CMAKE_SOURCE_DIR}/readme.md"
        "${CMAKE_SOURCE_DIR}/changelog.md"
        DESTINATION share/quake2rtx/
        COMPONENT shareware)

    # Package the icon/desktop file
    INSTALL(FILES
        "${CMAKE_SOURCE_DIR}/setup/q2rtx.desktop"
        DESTINATION share/applications/
        COMPONENT shareware)
    INSTALL(FILES
        "${CMAKE_SOURCE_DIR}/setup/q2rtx.png"
        DESTINATION share/pixmaps/
        COMPONENT shareware)

    # Install Client Wrapper
    INSTALL(FILES
        "${CMAKE_SOURCE_DIR}/setup/q2rtx.sh"
        DESTINATION games/
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
        COMPONENT shareware
	RENAME q2rtx)

    # Install PAK file finder
    INSTALL(FILES
        "${CMAKE_SOURCE_DIR}/setup/find-retail-paks.sh"
        DESTINATION share/quake2rtx/bin
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
        COMPONENT shareware)
ENDIF()
