# THE DOOM 3 ENGINE DLL - hooked into dhewm3's own CMake project (2026-11-27)
#
# dhewm3's neo/CMakeLists.txt builds the engine as an executable that owns the
# process. Q2RTX needs it as a guest DLL behind our platform layer
# (sys/d3e_main.cpp). Rather than copy dhewm3's source lists and compiler
# settings (or edit extern/dhewm3, a plain clone), configure dhewm3's project
# with this file as its CMAKE_PROJECT_INCLUDE; it defers d3engine_targets.cmake
# to the end of dhewm3's CMakeLists, when src_core, idlib, ldflags and the rest
# exist:
#
#   cmake -G Ninja -S extern/dhewm3/neo -B extern/dhewm3/build-q2rtx
#     -DCMAKE_PROJECT_INCLUDE=C:/Q2RTX/src/doom3/d3engine.cmake
#     -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCORE=OFF -DDEDICATED=OFF -DBASE=ON
#     -DD3XP=ON -DIMGUI=OFF -DSDL2=ON  (+ the SDL2 / OpenAL paths)
#
# Out come d3engine.dll, base.dll and d3xp.dll (dhewm3's game code, untouched)
# and d3host.exe (the headless test host). All of it is Doom 3 code or links
# it, so none of it is ever part of q2rtx.exe (license rule).

# CMake includes this after EVERY project() call, OpenAL Soft's below too: once
if(D3E_PROJECT_INCLUDED)
	return()
endif()
set(D3E_PROJECT_INCLUDED ON)

# (a deferred call's arguments are read when it runs, by then
# CMAKE_CURRENT_LIST_DIR is dhewm3's: the path is kept in a variable now)
set(D3E_TARGETS_FILE "${CMAKE_CURRENT_LIST_DIR}/d3engine_targets.cmake")
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL include "${D3E_TARGETS_FILE}")

# Sound (2026-11-28): OpenAL Soft - Q2RTX's extern/openal-soft - built again
# here as a static library, the OpenAL target d3engine links. The DLL's copy
# keeps its own devices and current context, so the game's sound and Quake II's
# never share an OpenAL state. Q2RTX's own build of it is /MT
# (FORCE_STATIC_VCRT); this one has the DLL's CRT, /MD. Here, not with the
# targets: a deferred call may not add a subdirectory.
set(LIBTYPE STATIC)
foreach(d3e_al_off FORCE_STATIC_VCRT ALSOFT_UTILS ALSOFT_EXAMPLES ALSOFT_UPDATE_BUILD_VERSION ALSOFT_INSTALL
		ALSOFT_INSTALL_CONFIG ALSOFT_INSTALL_HRTF_DATA ALSOFT_INSTALL_AMBDEC_PRESETS ALSOFT_INSTALL_EXAMPLES
		ALSOFT_INSTALL_UTILS)
	set(${d3e_al_off} OFF CACHE BOOL "" FORCE)
endforeach()
if(NOT CMAKE_POLICY_VERSION_MINIMUM)
	set(CMAKE_POLICY_VERSION_MINIMUM 3.5)	# its cmake_minimum_required(3.0.2), as Q2RTX's CMakeLists does
endif()
get_filename_component(D3E_OPENAL_DIR "${CMAKE_CURRENT_LIST_DIR}/../../extern/openal-soft" ABSOLUTE)
add_subdirectory("${D3E_OPENAL_DIR}" "${CMAKE_BINARY_DIR}/openal-soft" EXCLUDE_FROM_ALL)

# THE MESSAGE THREAD ENDS (2026-12-07; client/doom3.c THE DLL REALLY GOES).
# OpenAL Soft's WASAPI backend starts a message thread, detached, and never
# ends it - and a running std::thread keeps the module its code is in loaded
# (the C runtime's _beginthreadex), so FreeLibrary never let go of this DLL:
# Doom 3, shut down for another game's map, could not start again ("init
# called twice"). Measured with d3host -restart: STILL LOADED on WASAPI,
# unloaded on the wave and DirectSound drivers. The DLL's OpenAL builds a
# copy of wasapi.cpp made here from the submodule's, with
# d3e_openal_end_threads() added: it ends that thread (sys/d3e_main.cpp
# d3e_shutdown, after the engine's sound is shut down). extern/openal-soft
# stays as it is, and Q2RTX's own OpenAL with it.
set(D3E_OPENAL_END_THREADS OFF)
if(TARGET OpenAL)
	get_target_property(d3e_al_sources OpenAL SOURCES)
	list(FIND d3e_al_sources "alc/backends/wasapi.cpp" d3e_al_wasapi)
else()
	set(d3e_al_wasapi -1)
endif()
if(d3e_al_wasapi GREATER_EQUAL 0)
	set(d3e_wasapi_in "${D3E_OPENAL_DIR}/alc/backends/wasapi.cpp")
	set(d3e_wasapi_out "${CMAKE_BINARY_DIR}/d3e_openal/wasapi.cpp")
	file(READ "${d3e_wasapi_in}" d3e_wasapi)
	set(d3e_wasapi_include [=[#include "wasapi.h"]=])
	set(d3e_wasapi_detach [=[std::thread{&WasapiProxy::messageHandler, &promise}.detach();]=])
	foreach(d3e_anchor "${d3e_wasapi_include}" "${d3e_wasapi_detach}" "MsgType::QuitThread")
		string(FIND "${d3e_wasapi}" "${d3e_anchor}" d3e_at)
		if(d3e_at LESS 0)
			message(FATAL_ERROR "d3engine: ${d3e_wasapi_in} no longer has '${d3e_anchor}' - see THE MESSAGE THREAD ENDS in ${CMAKE_CURRENT_LIST_FILE}")
		endif()
	endforeach()
	string(REPLACE "${d3e_wasapi_include}"
		[=[#include "alc/backends/wasapi.h"
static bool d3e_wasapi_thread;  /* its message thread runs (d3e_openal_end_threads) */]=]
		d3e_wasapi "${d3e_wasapi}")
	string(REPLACE "${d3e_wasapi_detach}" "${d3e_wasapi_detach} d3e_wasapi_thread = true;" d3e_wasapi "${d3e_wasapi}")
	string(APPEND d3e_wasapi [=[

/* Q2RTX, d3engine.dll's OpenAL only (src/doom3/d3engine.cmake THE MESSAGE
   THREAD ENDS): the message thread's loop ends at QuitThread, and the message's
   promise, never kept, makes the future ready as it goes. */
extern "C" void d3e_openal_end_threads(void)
{
    if(!d3e_wasapi_thread)
        return;
    d3e_wasapi_thread = false;
    WasapiProxy::pushMessageStatic(MsgType::QuitThread).wait_for(std::chrono::seconds{2});
}
]=])
	file(CONFIGURE OUTPUT "${d3e_wasapi_out}" CONTENT "${d3e_wasapi}" @ONLY)
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${d3e_wasapi_in}")
	set_source_files_properties("${d3e_wasapi_in}" DIRECTORY "${D3E_OPENAL_DIR}" PROPERTIES HEADER_FILE_ONLY ON)
	target_sources(OpenAL PRIVATE "${d3e_wasapi_out}")
	set(D3E_OPENAL_END_THREADS ON)
endif()
