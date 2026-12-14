# Run at the end of dhewm3's neo/CMakeLists.txt (see d3engine.cmake), in its
# directory scope: dhewm3's source lists, flags and the idlib target exist.

if(NOT WIN32)
	message(FATAL_ERROR "d3engine: only the Windows platform layer is written so far")
endif()

set(D3E_DIR "${CMAKE_CURRENT_LIST_DIR}")
get_filename_component(D3E_INC "${D3E_DIR}/../../inc" ABSOLUTE)

# dhewm3's Windows platform files, less the three that own the process:
# win_main.cpp (WinMain, Sys_Error's error box), win_syscon.cpp (the console
# window) and glimp.cpp (the SDL window) - sys/d3e_main.cpp and
# sys/stub/stub_gl.cpp stand in for them.
set(d3e_sys_dhewm3
	sys/cpu.cpp
	sys/threads.cpp
	sys/events.cpp
	sys/sys_local.cpp
	sys/win32/win_input.cpp
	sys/win32/win_net.cpp
	sys/win32/win_shared.cpp
)

# stub_gl.cpp's GLimp_ExtensionPointer gives one empty function for every
# name, so the renderer's init refused it; sys/d3e_nullgl.cpp answers instead
set_source_files_properties(${src_stub_gl} PROPERTIES
	COMPILE_DEFINITIONS "GLimp_ExtensionPointer=GLimp_ExtensionPointer_dhewm3_stub")

# what dhewm3's own core executable is built from, with ours for the above.
# Sound: the OpenAL target d3engine.cmake adds (a static OpenAL Soft of the
# DLL's own; 2026-11-28 - the stub, s_noSound 1, until then).
# renderer/tr_backend.cpp draws with GL: sys/d3e_backend.cpp is a copy of it
# that hands each view to the scene export (sys/d3e_scene.cpp) instead
# renderer/tr_guisurf.cpp emits a GUI into the view: sys/d3e_guisurf.cpp is a
# copy of it that has sys/d3e_gui.cpp rasterize it into an image instead
# ui/DeviceContext.cpp: sys/d3e_devicecontext.cpp is a copy of it whose
# anchored windows take d3e_hudScale - the HUD at half size (sys/d3e_hud.cpp)
# renderer/RenderSystem.cpp reads views back from GL for files (objective
# pictures, savegame previews): sys/d3e_rendersystem.cpp is a copy of it whose
# CaptureRenderToFile has the host draw the view instead (sys/d3e_scene.cpp)
# sound/snd_world.cpp sends every sound to the room's reverb alike:
# sys/d3e_snd_world.cpp is a copy of it that sends the characters' voices at
# d3e_voiceReverb of that
# ui/Window.cpp restores a simple window's transition from a savegame by an
# idWindow's layout: sys/d3e_window.cpp is a copy of it that uses the simple
# window's (the HUD's "Game Saved" fade came back as a bar on every load)
set(d3e_core ${src_core})
list(LENGTH src_core d3e_core_before)
list(REMOVE_ITEM d3e_core renderer/tr_backend.cpp renderer/tr_guisurf.cpp ui/DeviceContext.cpp renderer/RenderSystem.cpp
	sound/snd_world.cpp ui/Window.cpp)
list(LENGTH d3e_core d3e_core_after)
math(EXPR d3e_core_removed "${d3e_core_before} - ${d3e_core_after}")
if(NOT d3e_core_removed EQUAL 6)
	message(FATAL_ERROR "d3engine: renderer/tr_backend.cpp, tr_guisurf.cpp, ui/DeviceContext.cpp, renderer/RenderSystem.cpp, sound/snd_world.cpp or ui/Window.cpp is not in src_core under that name")
endif()

add_library(d3engine SHARED
	${d3e_core}
	${src_stub_gl}
	${d3e_sys_dhewm3}
	${src_editor_tools}
	"${D3E_DIR}/sys/d3e_main.cpp"
	"${D3E_DIR}/sys/d3e_nullgl.cpp"
	"${D3E_DIR}/sys/d3e_backend.cpp"
	"${D3E_DIR}/sys/d3e_scene.cpp"
	"${D3E_DIR}/sys/d3e_gui.cpp"
	"${D3E_DIR}/sys/d3e_guisurf.cpp"
	"${D3E_DIR}/sys/d3e_devicecontext.cpp"
	"${D3E_DIR}/sys/d3e_hud.cpp"
	"${D3E_DIR}/sys/d3e_menu.cpp"
	"${D3E_DIR}/sys/d3e_rendersystem.cpp"
	"${D3E_DIR}/sys/d3e_snd_world.cpp"
	"${D3E_DIR}/sys/d3e_window.cpp"
	"${D3E_INC}/doom3/d3engine.h"
)
set_target_properties(d3engine PROPERTIES PREFIX "")
# AL_LIBTYPE_STATIC: openal-soft's headers otherwise declare every al* function
# dllimport, which the static OpenAL built above is not
set_target_properties(d3engine PROPERTIES COMPILE_DEFINITIONS "__DOOM_DLL__;AL_LIBTYPE_STATIC;${TOOLS_DEFINES}")
# its OpenAL's WASAPI message thread can be ended (d3engine.cmake THE MESSAGE THREAD ENDS)
if(D3E_OPENAL_END_THREADS)
	target_compile_definitions(d3engine PRIVATE D3E_OPENAL_END_THREADS)
endif()
target_include_directories(d3engine PRIVATE "${CMAKE_SOURCE_DIR}/libs/imgui" "${D3E_INC}")
set_target_properties(d3engine PROPERTIES LINK_FLAGS "${ldflags}")
target_link_libraries(d3engine
	idlib
	OpenAL
	${CURL_LIBRARY}
	${SDLx_LIBRARY}
	${sys_libs}
)

# the headless test host: plain C, ours, only the d3engine.h interface
add_executable(d3host "${D3E_DIR}/host/d3host.c")
target_include_directories(d3host PRIVATE "${D3E_INC}")
target_link_libraries(d3host dbghelp)    # the crash stack, named from the PDBs
add_dependencies(d3host d3engine)
if(TARGET base)
	add_dependencies(d3host base)
endif()
if(TARGET d3xp)
	add_dependencies(d3host d3xp)
endif()

# Q2RTX loads the engine from <basedir>/d3engine (client/doom3.c): each DLL,
# and its PDB for crash stacks, is copied there whenever it is built
get_filename_component(D3E_RUNTIME_DIR "${D3E_DIR}/../../d3engine" ABSOLUTE)
foreach(d3e_target d3engine base d3xp)
	if(TARGET ${d3e_target})
		add_custom_command(TARGET ${d3e_target} POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E make_directory "${D3E_RUNTIME_DIR}"
			COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${d3e_target}>" "${D3E_RUNTIME_DIR}"
			COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_PDB_FILE:${d3e_target}>" "${D3E_RUNTIME_DIR}"
			VERBATIM)
	endif()
endforeach()
