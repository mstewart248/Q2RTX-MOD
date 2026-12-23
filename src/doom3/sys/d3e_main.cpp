/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.

This file is part of the Doom 3 GPL Source Code ("Doom 3 Source Code").

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

/*
THE DOOM 3 ENGINE DLL'S PLATFORM LAYER (Q2RTX, 2026-11-27)

dhewm3's Windows build owns the process: WinMain, an SDL window, a console
window, and an error box Sys_Error waits on until someone closes it. Inside
Q2RTX the engine is a guest, so this file takes the place of dhewm3 1.5.5's
sys/win32/win_main.cpp and win_syscon.cpp (adapted from them) and
sys/stub/stub_gl.cpp takes the place of sys/glimp.cpp:

- no window, no console window, no message box: text goes to the host's
  print(), and the engine's own SDL is started with the dummy video driver;
- a fatal error unwinds back to the host (d3eFatal) instead of ending the
  process, and the host reads it from error();
- the frame loop is the host's: frame() is one pass of dhewm3's main loop;
- paths are the host's: base_path holds base/ and d3xp/, save_path takes the
  configs and savegames, and the game DLLs (base.dll, d3xp.dll) are found
  next to this DLL.

The interface is inc/doom3/d3engine.h. This file builds only into
d3engine.dll (src/doom3/d3engine_targets.cmake): Doom 3 code never goes into
the Q2RTX exe.
*/

#include "sys/platform.h"
#include "idlib/CmdArgs.h"
#include "framework/async/AsyncNetwork.h"
#include "framework/Licensee.h"
#include "framework/Common.h"
#include "framework/CmdSystem.h"
#include "framework/Game.h"
#include "framework/DeclManager.h"
#include "framework/DeclEntityDef.h"	// BURN DELAY: the defs' "burnaway"
#include "cm/CollisionModel.h"			// floor_below
#include "renderer/Material.h"			// CONTENTS_SOLID
#include "sound/sound.h"
#include "sys/sys_local.h"

#include "sys/win32/win_local.h"

#include <errno.h>
#include <float.h>
#include <fcntl.h>
#include <direct.h>
#include <io.h>
#include <shlobj.h>
#include <intrin.h>

#ifndef __MRC__
#include <sys/types.h>
#include <sys/stat.h>
#endif

#undef strcmp // get rid of "#define strcmp idStr::Cmp", it conflicts with SDL headers

#include "sys/sys_sdl.h"

#include "doom3/d3engine.h"

void D3E_BeginScene( void );            // d3e_scene.cpp
void D3E_GuiShutdown( void );           // d3e_gui.cpp
void D3E_AnchorHud( void );             // d3e_hud.cpp: the HUD at d3e_hudScale
void D3E_ArcadeCrosshair( bool playing );   // d3e_hud.cpp: the crosshair off while the arcade has the player
void D3E_GuiSizeScrollbars( void );     // d3e_gui.cpp: GUI scrollbars' sizes (no renderer loads them)
void D3E_MenuTrim( void );              // d3e_menu.cpp: the main menu's extra buttons hidden
void D3E_MenuOpen( bool open );
void D3E_MenuCursorDrawn( bool drawn );
const d3e_scene_t *D3E_GetScene( void );
void D3E_SetLook( int look, const float angles[3], const double taken[2] );	// d3e_scene.cpp (LOOK AHEAD)
void D3E_SetSceneLate( float ms );						// d3e_scene.cpp (THE GAME'S OWN THREAD)

idCVar Win32Vars_t::win_outputDebugString( "win_outputDebugString", "0", CVAR_SYSTEM | CVAR_BOOL, "" );
idCVar Win32Vars_t::win_outputEditString( "win_outputEditString", "1", CVAR_SYSTEM | CVAR_BOOL, "" );
idCVar Win32Vars_t::win_viewlog( "win_viewlog", "0", CVAR_SYSTEM | CVAR_INTEGER, "" );

Win32Vars_t	win32;

/*
==============================================================================

THE HOST

==============================================================================
*/

static const d3e_import_t *host;

/* THE GAME'S OWN THREAD (API version 28; the host's d3_thread - see below,
   before d3e_init). onWorker marks that thread: it runs the engine's frames,
   while the engine's main thread (Sys_IsMainThread: the host's, which called
   init) only calls into it between them, holding engineCrit. */
static thread_local bool	onWorker;
static bool					threaded;		// the host's switch (host thread)
static CRITICAL_SECTION		engineCrit;		// held while the engine runs: a frame on the worker, a host call into it
static CRITICAL_SECTION		mouseCrit;		// the mouse held for the tics (MOUSE PACING), LOOK AHEAD's state
static CRITICAL_SECTION		queueCrit;		// commands for the engine; loading screens for the host
static bool					locksReady;

// the engine, from a host call: waits while the worker runs a frame
struct EngineLock {
	bool held;
	EngineLock() : held( threaded && !onWorker ) {
		if ( held ) {
			EnterCriticalSection( &engineCrit );
		}
	}
	~EngineLock() {
		if ( held ) {
			LeaveCriticalSection( &engineCrit );
		}
	}
};

struct MouseLock {
	MouseLock() { EnterCriticalSection( &mouseCrit ); }
	~MouseLock() { LeaveCriticalSection( &mouseCrit ); }
};

/* A loading screen drawn while the worker loads a map: kept for the host's
   thread, which waits in frame() showing it, as a load in frame() held it
   (ThreadedFrame). */
static unsigned char	*loadPixels;	// queueCrit
static int				loadWidth, loadHeight;
static bool				loadNew;
static volatile bool	workerLoading;	// the worker is in a frame that loads a map
static HANDLE			loadEvent;		// set when it posts a picture or its frame ends

// Doom 3's loading screen to the host (d3e_gui.cpp, API 16)
bool D3E_HostWantsLoading( void ) {
	return host && host->loading;
}

void D3E_HostLoading( const unsigned char *rgba, int width, int height ) {
	if ( !host || !host->loading ) {
		return;
	}
	if ( onWorker ) {
		if ( !rgba || width <= 0 || height <= 0 ) {
			return;
		}
		const size_t size = (size_t)width * height * 4;
		EnterCriticalSection( &queueCrit );
		if ( !loadPixels || loadWidth != width || loadHeight != height ) {
			free( loadPixels );
			loadPixels = (unsigned char *)malloc( size );
		}
		if ( loadPixels ) {
			memcpy( loadPixels, rgba, size );
			loadWidth = width;
			loadHeight = height;
			loadNew = true;
		}
		workerLoading = true;
		LeaveCriticalSection( &queueCrit );
		SetEvent( loadEvent );
		return;
	}
	host->loading( rgba, width, height );
}

// the worker's newest loading screen, to the host (its thread)
static void DeliverLoading( void ) {
	static unsigned char *pixels;
	static size_t pixelsSize;
	int w = 0, h = 0;
	EnterCriticalSection( &queueCrit );
	if ( loadNew && loadPixels ) {
		const size_t size = (size_t)loadWidth * loadHeight * 4;
		if ( size > pixelsSize ) {
			free( pixels );
			pixels = (unsigned char *)malloc( size );
			pixelsSize = pixels ? size : 0;
		}
		if ( pixels ) {
			memcpy( pixels, loadPixels, size );
			w = loadWidth;
			h = loadHeight;
		}
		loadNew = false;
	}
	LeaveCriticalSection( &queueCrit );
	if ( w && host && host->loading ) {
		host->loading( pixels, w, h );
	}
}

enum {
	ENGINE_OFF,			// before init
	ENGINE_RUNNING,
	ENGINE_QUIT,		// the engine quit: Sys_Quit
	ENGINE_DEAD			// a fatal error: Sys_Error
};
static int engineState = ENGINE_OFF;

// thrown by Sys_Error / Sys_Quit on the main thread, caught by the d3e_* entry points
struct d3eFatal {};
struct d3eQuit {};

static char fatalText[4096];

/*
Text printed on other threads (the async tic thread, sound): held here and
handed to the host on the main thread, the way dhewm3's Win_Frame held it
for the console window. An error on another thread is held too and turned
into a fatal error there.
*/
static CRITICAL_SECTION	printCrit;
static bool				printCritReady;
static char				heldText[64 * 1024];
static int				heldLength;
static bool				heldOverflow;
static bool				threadErrored;
static char				threadErrorText[4096];

static void HostPrint( const char *text ) {
	if ( host && host->print ) {
		host->print( text );
	}
}

static void FlushHeldText( void ) {
	// the host's print is its thread's: the worker's text waits for it
	if ( !printCritReady || onWorker ) {
		return;
	}
	EnterCriticalSection( &printCrit );
	if ( heldLength > 0 ) {
		HostPrint( heldText );
		heldLength = 0;
		heldText[0] = 0;
	}
	if ( heldOverflow ) {
		HostPrint( "(d3engine: text printed on other threads was cut off)\n" );
		heldOverflow = false;
	}
	LeaveCriticalSection( &printCrit );
}

static void HoldText( const char *text ) {
	if ( !printCritReady ) {
		return;
	}
	EnterCriticalSection( &printCrit );
	int len = (int)strlen( text );
	if ( heldLength + len + 1 > (int)sizeof( heldText ) ) {
		heldOverflow = true;
	} else {
		memcpy( heldText + heldLength, text, len + 1 );
		heldLength += len;
	}
	LeaveCriticalSection( &printCrit );
}

/*
==============================================================================

ERRORS, QUITTING, PRINTING (win_main.cpp)

==============================================================================
*/

/*
=============
Sys_Error

dhewm3 shows the console window with the error and waits for it to be
closed. Here it unwinds to the host's call, which reports it: the engine
has shut itself down already when this comes from common->FatalError.
=============
*/
void Sys_Error( const char *error, ... ) {
	va_list		argptr;
	char		text[4096];

	va_start( argptr, error );
	idStr::vsnPrintf( text, sizeof( text ), error, argptr );
	va_end( argptr );
	text[sizeof( text ) - 1] = 0;

	// the worker (THE GAME'S OWN THREAD) runs the engine's frames: it unwinds
	// to its own frame as the main thread does to the host's call
	if ( !Sys_IsMainThread() && !onWorker ) {
		// to avoid deadlocks this mustn't unwind another thread: the main
		// thread reports it after its frame (d3e_frame)
		if ( printCritReady ) {
			EnterCriticalSection( &printCrit );
			if ( !threadErrored ) {
				idStr::Copynz( threadErrorText, text, sizeof( threadErrorText ) );
				threadErrored = true;
			}
			LeaveCriticalSection( &printCrit );
		}
		OutputDebugString( text );
		return;
	}

	OutputDebugString( text );
	idStr::Copynz( fatalText, text, sizeof( fatalText ) );
	engineState = ENGINE_DEAD;

	Sys_ShutdownInput();
	timeEndPeriod( 1 );

	throw d3eFatal();
}

/*
==============
Sys_Quit

common->Quit has shut the engine down already.
==============
*/
void Sys_Quit( void ) {
	timeEndPeriod( 1 );
	Sys_ShutdownInput();
	engineState = ENGINE_QUIT;
	throw d3eQuit();
}

/*
==============
Sys_Printf
==============
*/
enum {
	MAXPRINTMSG = 4096
};

void Sys_Printf( const char *fmt, ... ) {
	char		msg[MAXPRINTMSG];

	va_list argptr;
	va_start( argptr, fmt );
	idStr::vsnPrintf( msg, MAXPRINTMSG - 1, fmt, argptr );
	va_end( argptr );
	msg[sizeof( msg ) - 1] = '\0';

	// not to the console: the renderer's note on a surface whose material says
	// "deform sprite" and which is not made of quads - drawn without the deform,
	// and said again for every such surface, every frame, in Doom 3 itself too
	// (delta1; Matt, 2026-12-22: "can we just get rid of this spam"). Here and
	// not in tr_deform.cpp: dhewm3 stays as released, the builds check it out.
	if ( strstr( msg, "R_AutospriteDeform:" ) && strstr( msg, "WARNING" ) ) {
		return;
	}

	if ( win32.win_outputDebugString.GetBool() ) {
		OutputDebugString( msg );
	}
	if ( Sys_IsMainThread() ) {
		HostPrint( msg );
	} else {
		HoldText( msg );
	}
}

/*
==============
Sys_DebugPrintf
==============
*/
void Sys_DebugPrintf( const char *fmt, ... ) {
	char msg[MAXPRINTMSG];

	va_list argptr;
	va_start( argptr, fmt );
	idStr::vsnPrintf( msg, MAXPRINTMSG - 1, fmt, argptr );
	msg[sizeof( msg ) - 1] = '\0';
	va_end( argptr );

	OutputDebugString( msg );
	if ( Sys_IsMainThread() ) {
		HostPrint( msg );
	} else {
		HoldText( msg );
	}
}

/*
==============
Sys_DebugVPrintf
==============
*/
void Sys_DebugVPrintf( const char *fmt, va_list arg ) {
	char msg[MAXPRINTMSG];

	idStr::vsnPrintf( msg, MAXPRINTMSG - 1, fmt, arg );
	msg[sizeof( msg ) - 1] = '\0';

	OutputDebugString( msg );
	if ( Sys_IsMainThread() ) {
		HostPrint( msg );
	} else {
		HoldText( msg );
	}
}

/*
==============================================================================

THE CONSOLE WINDOW (win_syscon.cpp): there is none

==============================================================================
*/

void Sys_CreateConsole( void ) {
}

void Sys_DestroyConsole( void ) {
}

void Sys_ShowConsole( int visLevel, bool quitOnClose ) {
}

// console input comes from the host's command()
char *Sys_ConsoleInput( void ) {
	return NULL;
}

// only the --help text uses it (Common.cpp checkForHelp)
void Conbuf_AppendText( const char *pMsg ) {
	HostPrint( pMsg );
}

void Win_SetErrorText( const char *buf ) {
}

/*
==============================================================================

WINDOW, FILES, PATHS (win_main.cpp)

==============================================================================
*/

void Sys_ShowWindow( bool show ) {
}

bool Sys_IsWindowVisible( void ) {
	return false;
}

void Sys_Mkdir( const char *path ) {
	_mkdir( path );
}

ID_TIME_T Sys_FileTimeStamp( FILE *fp ) {
	struct _stat st;
	_fstat( _fileno( fp ), &st );
	return (long) st.st_mtime;
}

const char *Sys_Cwd( void ) {
	static char cwd[MAX_OSPATH];

	_getcwd( cwd, sizeof( cwd ) - 1 );
	cwd[MAX_OSPATH-1] = 0;

	return cwd;
}

// a host path with forward slashes and no trailing slash
static void HostPath( const char *in, idStr &path ) {
	path = in ? in : "";
	path.BackSlashesToSlashes();
	path.StripTrailing( '/' );
}

// makes every folder of the path that is missing
static void MakePath( const char *path ) {
	char buf[MAX_OSPATH];
	idStr::Copynz( buf, path, sizeof( buf ) );
	for ( char *s = buf + 1; *s; s++ ) {
		if ( *s == '/' && s[-1] != ':' ) {
			*s = 0;
			_mkdir( buf );
			*s = '/';
		}
	}
	_mkdir( buf );
}

/*
==============
Sys_GetPath

PATH_BASE and PATH_SAVE / PATH_CONFIG are the host's, never the registry's
or "My Games/dhewm3": a Doom 3 install elsewhere is not the one Q2RTX was
given. PATH_EXE is this DLL, so FindDLL picks the game DLLs up beside it.
==============
*/
bool Sys_GetPath( sysPath_t type, idStr &path ) {
	char buf[MAX_OSPATH];

	switch ( type ) {
	case PATH_BASE:
		if ( !host || !host->base_path || !host->base_path[0] ) {
			return false;
		}
		HostPath( host->base_path, path );
		return true;

	case PATH_CONFIG:
	case PATH_SAVE:
		if ( !host || !host->save_path || !host->save_path[0] ) {
			return false;
		}
		HostPath( host->save_path, path );
		MakePath( path.c_str() );
		return true;

	case PATH_EXE: {
		HMODULE self = NULL;
		if ( !GetModuleHandleEx( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		                         (LPCSTR)&Sys_GetPath, &self ) ) {
			return false;
		}
		DWORD len = GetModuleFileName( self, buf, sizeof( buf ) - 1 );
		if ( !len || len >= sizeof( buf ) - 1 ) {
			return false;
		}
		buf[len] = 0;
		path = buf;
		path.BackSlashesToSlashes();
		return true;
	}
	}

	return false;
}

/*
==============
Sys_ListFiles
==============
*/
int Sys_ListFiles( const char *directory, const char *extension, idStrList &list ) {
	idStr		search;
	struct _finddata_t findinfo;
	intptr_t	findhandle;
	int			flag;

	if ( !extension ) {
		extension = "";
	}

	// passing a slash as extension will find directories
	if ( extension[0] == '/' && extension[1] == 0 ) {
		extension = "";
		flag = 0;
	} else {
		flag = _A_SUBDIR;
	}

	sprintf( search, "%s\\*%s", directory, extension );

	// search
	list.Clear();

	findhandle = _findfirst( search, &findinfo );
	if ( findhandle == -1 ) {
		return -1;
	}

	do {
		if ( flag ^ ( findinfo.attrib & _A_SUBDIR ) ) {
			list.Append( findinfo.name );
		}
	} while ( _findnext( findhandle, &findinfo ) != -1 );

	_findclose( findhandle );

	return list.Num();
}

/*
================
Sys_GetClipboardData
================
*/
char *Sys_GetClipboardData( void ) {
	char *data = NULL;
	char *cliptext;

	if ( OpenClipboard( NULL ) != 0 ) {
		HANDLE hClipboardData;

		if ( ( hClipboardData = GetClipboardData( CF_TEXT ) ) != 0 ) {
			if ( ( cliptext = (char *)GlobalLock( hClipboardData ) ) != 0 ) {
				data = (char *)Mem_Alloc( GlobalSize( hClipboardData ) + 1 );
				strcpy( data, cliptext );
				GlobalUnlock( hClipboardData );

				strtok( data, "\n\r\b" );
			}
		}
		CloseClipboard();
	}
	return data;
}

void Sys_FreeClipboardData( char* data ) {
	Mem_Free( data );
}

/*
================
Sys_SetClipboardData
================
*/
void Sys_SetClipboardData( const char *string ) {
	HGLOBAL HMem;
	char *PMem;

	HMem = (char *)::GlobalAlloc( GMEM_MOVEABLE | GMEM_DDESHARE, strlen( string ) + 1 );
	if ( HMem == NULL ) {
		return;
	}
	PMem = (char *)::GlobalLock( HMem );
	if ( PMem == NULL ) {
		::GlobalFree( HMem );
		return;
	}
	lstrcpy( PMem, string );
	::GlobalUnlock( HMem );
	if ( !OpenClipboard( 0 ) ) {
		::GlobalFree( HMem );
		return;
	}
	EmptyClipboard();
	SetClipboardData( CF_TEXT, HMem );
	CloseClipboard();
}

/*
========================================================================

DLL LOADING (win_main.cpp)

========================================================================
*/

uintptr_t Sys_DLL_Load( const char *dllName ) {
	HINSTANCE	libHandle;
	libHandle = LoadLibrary( dllName );
	if ( libHandle ) {
		// since we can't have LoadLibrary load only from the specified path, check it did the right thing
		char loadedPath[ MAX_OSPATH ];
		GetModuleFileName( libHandle, loadedPath, sizeof( loadedPath ) - 1 );
		if ( idStr::IcmpPath( dllName, loadedPath ) ) {
			Sys_Printf( "ERROR: LoadLibrary '%s' wants to load '%s'\n", dllName, loadedPath );
			Sys_DLL_Unload( (uintptr_t)libHandle );
			return 0;
		}
	} else {
		DWORD e = GetLastError();

		if ( e == 0x7E ) {
			// "The specified module could not be found." - expected when trying different paths
			return 0;
		}

		if ( e == 0xC1 ) {
			common->Warning( "LoadLibrary( \"%s\" ) Failed ! [%i (0x%X)]\tprobably the DLL is of the wrong architecture, "
			                 "like x64 instead of x86 (this build of dhewm3 expects %s)",
			                 dllName, e, e, D3_ARCH );
			return 0;
		}

		LPVOID msgBuf = NULL;
		FormatMessage( FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
		               NULL, e, MAKELANGID( LANG_NEUTRAL, SUBLANG_DEFAULT ), (LPTSTR)&msgBuf, 0, NULL );
		common->Warning( "LoadLibrary( \"%s\" ) Failed ! [%i (0x%X)]\t%s", dllName, e, e, msgBuf );
		::LocalFree( msgBuf );
	}
	return (uintptr_t)libHandle;
}

void *Sys_DLL_GetProcAddress( uintptr_t dllHandle, const char *procName ) {
	void * adr = (void*)GetProcAddress( (HINSTANCE)dllHandle, procName );
	if ( !adr ) {
		DWORD e = GetLastError();
		LPVOID msgBuf = NULL;
		FormatMessage( FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
		               NULL, e, MAKELANGID( LANG_NEUTRAL, SUBLANG_DEFAULT ), (LPTSTR)&msgBuf, 0, NULL );
		idStr errorStr = va( "[%i (0x%X)]\t%s", e, e, msgBuf );
		if ( errorStr.Length() ) {
			common->Warning( "GetProcAddress( %p %s) Failed ! %s", (void *)dllHandle, procName, errorStr.c_str() );
		}
		::LocalFree( msgBuf );
	}
	return adr;
}

void Sys_DLL_Unload( uintptr_t dllHandle ) {
	if ( !dllHandle ) {
		return;
	}
	if ( FreeLibrary( (HINSTANCE)dllHandle ) == 0 ) {
		int lastError = GetLastError();
		LPVOID lpMsgBuf = NULL;
		FormatMessage( FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM,
		               NULL, lastError, MAKELANGID( LANG_NEUTRAL, SUBLANG_DEFAULT ), (LPTSTR)&lpMsgBuf, 0, NULL );
		Sys_Error( "Sys_DLL_Unload: FreeLibrary failed - %s (%d)", lpMsgBuf, lastError );
	}
}

/*
================
Sys_Init

The cvar system must already be setup
================
*/
void Sys_Init( void ) {
	CoInitialize( NULL );

	// make sure the timer is high precision, otherwise NT gets 18ms resolution
	timeBeginPeriod( 1 );

	// RenderSystem_init.cpp reads the Windows version
	win32.osversion.dwOSVersionInfoSize = sizeof( win32.osversion );
	GetVersionEx( (LPOSVERSIONINFO)&win32.osversion );

	common->Printf( "%d MB System Memory\n", Sys_GetSystemRam() );
}

void Sys_Shutdown( void ) {
	CoUninitialize();
}

/*
==================
idSysLocal::OpenURL

A guest opens nothing on the desktop: it only says what it was asked.
==================
*/
void idSysLocal::OpenURL( const char *url, bool doexit ) {
	common->Printf( "Open URL: %s (not opened: Doom 3 runs inside Q2RTX)\n", url );
}

/*
==================
idSysLocal::StartProcess
==================
*/
void idSysLocal::StartProcess( const char *exePath, bool doexit ) {
	common->Printf( "Start process: %s (not started: Doom 3 runs inside Q2RTX)\n", exePath );
}

/*
==============================================================================

TIMING (win_main.cpp)

==============================================================================
*/

#if defined(_M_IX86) || defined(_M_X64)
  #define D3_CpuPause() _mm_pause()
#elif defined(_M_ARM) || defined(_M_ARM64)
  #define D3_CpuPause() __yield()
#endif

static double perfCountToMS = 0.0; // set in Win_InitTime()
static LARGE_INTEGER firstCount = { 0 };

static size_t pauseLoopsPer5usec = 100; // set in Win_InitTime()

static void Win_InitTime() {
	LARGE_INTEGER freq = { 0 };
	QueryPerformanceFrequency( &freq ); // in Hz
	perfCountToMS = 1000.0 / (double)freq.QuadPart;
	QueryPerformanceCounter( &firstCount );
	firstCount.QuadPart -= 1.5 / perfCountToMS; // make sure Sys_MillisecondsPrecise() always returns value >= 1

#ifdef D3_CpuPause
	// figure out how long D3_CpuPause() instructions take
	double before = Sys_MillisecondsPrecise();
	for ( int i = 0; i < 1000000; ++i ) {
		D3_CpuPause(); D3_CpuPause(); D3_CpuPause(); D3_CpuPause();
	}
	double after = Sys_MillisecondsPrecise();
	double onePauseIterTime = ( after - before ) / 1000000;
	if ( onePauseIterTime > 0.00000001 ) {
		pauseLoopsPer5usec = 0.005 / onePauseIterTime;
		if ( pauseLoopsPer5usec == 0 )
			pauseLoopsPer5usec = 1;
	} else {
		pauseLoopsPer5usec = 1000000;
	}
#endif
}

double Sys_MillisecondsPrecise() {
	LARGE_INTEGER cur;
	QueryPerformanceCounter( &cur );

	double ret = cur.QuadPart - firstCount.QuadPart;
	ret *= perfCountToMS;
	return ret;
}

/* The engine's waits for its next 60 Hz tic (idCommonLocal::Frame after its
   frame, idSessionLocal::Frame before) come here. The host's frame rate is
   its own, so d3e_frame runs the engine only once a tic has come, and while it
   does nothing waits: the wait after the frame, for the tic after, is the
   host's next call (d3e_frame, noTicWait). The flag is the main thread's
   alone: the async thread (idCommonLocal::AsyncThread, sound) paces itself
   with this sleep too, and must keep sleeping. */
static thread_local bool noTicWait;
static double nextTicMS;            // the engine's nextTicTime, Sys_MillisecondsPrecise
static int nextTicNumber;           // com_ticNumber when nextTicMS was taken

void Sys_SleepUntilPrecise( double targetTimeMS ) {
	if ( noTicWait ) {
		// every engine frame ends waiting for its next tic (Common.cpp
		// Com_WaitForNextTicStart): the tic clock, for the host's next_tic
		nextTicMS = targetTimeMS;
		nextTicNumber = com_ticNumber;
		return;
	}
	double msec = targetTimeMS - Sys_MillisecondsPrecise();
	if ( msec < 0.01 ) // don't bother for less than 10usec
		return;

	if ( msec > 2.0 ) {
		dword sleepMS = msec - 1.0; // wait for last MS or so in busy(-ish) loop below
		Sleep( sleepMS );
	}

	// wait for the remaining time with a busy loop, as that has higher precision
	do {
#ifdef D3_CpuPause
		for ( size_t i = 0; i < pauseLoopsPer5usec; ++i ) {
			D3_CpuPause(); D3_CpuPause(); D3_CpuPause(); D3_CpuPause();
		}
#endif
		msec = targetTimeMS - Sys_MillisecondsPrecise();
	} while ( msec >= 0.01 );
}

/*
The engine's next tic, Sys_MillisecondsPrecise: nextTicMS, a tic on for each
tic counted since it was taken (Com_UpdateTicNumber moves its nextTicTime on
as many tics as it adds to com_ticNumber). A frame that runs past its next
tic counts that tic itself and does not wait (idCommonLocal::Frame) - and
nextTicMS alone was then a tic behind: the host's smoothed view (doom3.c)
ran a tic ahead and stood on the newest view, 30 frames in 300 at 76 fps
(2026-11-28).
*/
extern idCVar com_timescale;

static double TicLengthMS( void ) {
	const float timescale = com_timescale.GetFloat();
	return ( 1000.0 / 60.0 ) / ( timescale > 0.0f ? timescale : 1.0f );	// Common.cpp com_preciseFrameLengthMS
}

static double EngineNextTic( void ) {
	if ( nextTicMS == 0.0 ) {
		return 0.0;
	}
	return nextTicMS + ( com_ticNumber - nextTicNumber ) * TicLengthMS();
}

/*
MOUSE PACING (d3e_mousePace 1). Doom 3 reads the mouse once a tic, at the
tic's start (idCommonLocal::Frame waits for it, then pumps its events). Here
a tic runs in whichever host frame comes after it, and the host reads the
mouse once a frame: a tic took one host frame's motion or two - a steady turn
went 2.64 or 5.28 degrees a tic at 76 fps, and the smoothed view turned 1 to
6 degrees a frame (2026-11-28; Matt: "the camera and movement frame pacing
seems weird. Like it doesn't animate smoothly"). So the host's motion is
held, each piece spread over the time since the frame before, and a tic is
given what had come by its start - as Doom 3's own read would have.
*/
static idCVar d3e_mousePace( "d3e_mousePace", "1", CVAR_SYSTEM | CVAR_BOOL,
	"the mouse is given to the game as it moved by each tic's start (0 = as the host read it, at the next frame)" );

struct mouseSpan_t {
	double	from, to;		// Sys_MillisecondsPrecise: the time it moved over
	float	dx, dy;
};
static mouseSpan_t	mouseSpans[64];
static int			numMouseSpans;
static double		mouseFrameMS;	// the last d3e_frame's start: when the host last read the mouse
static double		mouseLastMS;	// the newest span's end
static float		mouseCarryX, mouseCarryY;	// parts of a count, for the next tic
static float		lookGivenX, lookGivenY;		// counts on the game's queue since its last tic (LOOK AHEAD)

static void PushMouseMotion( int dx, int dy ) {
	if ( !dx && !dy ) {
		return;
	}
	lookGivenX += dx;
	lookGivenY += dy;
	SDL_Event ev;
	memset( &ev, 0, sizeof( ev ) );
	ev.type = SDL_MOUSEMOTION;
	ev.motion.xrel = dx;
	ev.motion.yrel = dy;
	SDL_PushEvent( &ev );
}

// to the game, the motion up to (until); all of it at 0
static void GiveMouseMotion( double until ) {
	float x = mouseCarryX, y = mouseCarryY;
	int kept = 0;
	for ( int i = 0; i < numMouseSpans; i++ ) {
		mouseSpan_t s = mouseSpans[i];
		if ( until <= 0.0 || s.to <= until ) {
			x += s.dx;
			y += s.dy;
			continue;
		}
		if ( s.from < until ) {		// a part: as much as of its time
			const float f = (float)( ( until - s.from ) / ( s.to - s.from ) );
			x += s.dx * f;
			y += s.dy * f;
			s.dx -= s.dx * f;
			s.dy -= s.dy * f;
			s.from = until;
		}
		mouseSpans[kept++] = s;
	}
	numMouseSpans = kept;
	const int ix = (int)x, iy = (int)y;
	mouseCarryX = x - ix;
	mouseCarryY = y - iy;
	PushMouseMotion( ix, iy );
}

// the host's motion, read since its last frame: held for the tics
static void HoldMouseMotion( int dx, int dy ) {
	const double now = Sys_MillisecondsPrecise();
	double from = Max( mouseFrameMS, mouseLastMS );
	if ( from <= 0.0 || from > now || now - from > 100.0 ) {
		from = now;		// the first after a stop: all at once
	}
	mouseLastMS = now;
	if ( numMouseSpans == (int)( sizeof( mouseSpans ) / sizeof( mouseSpans[0] ) ) ) {
		GiveMouseMotion( 0.0 );		// no tic for a long while
	}
	mouseSpan_t &s = mouseSpans[numMouseSpans++];
	s.from = from;
	s.to = now;
	s.dx = (float)dx;
	s.dy = (float)dy;
}

/*
LOOK AHEAD (API version 27; the host's d3_look_ahead). Matt, 2026-12-04: "The
Doom3 camera has never felt great. I think it's okay if you are just moving
with a steady camera but when using the mouse it feels slow." The game turns
its view from the mouse once a tic, and the host draws its views a tic behind
(client/doom3.c SMOOTHING): a turn showed 16.7 ms later than Quake II's,
which turns its view from the mouse every frame. So the host is told how far
the motion the game has not taken yet will turn the view - what is held for
its next tic (MOUSE PACING) and what is on its queue, in degrees as
idUsercmdGenLocal::MouseMove makes them (sensitivity, m_yaw, m_pitch,
m_invertLook), the pitch kept within pm_minviewpitch .. pm_maxviewpitch as
idPlayer::UpdateViewAngles keeps it - and draws the newest view turned by it.

Only while the game is seen to turn as it is told: after each tic the
player's view angles (idGameEdit::PlayerGetViewAngles) are checked against
the motion that tic took, an axis at a time. A cinematic, the PDA, death, an
influence's slow turn, centerview, the strafe button, in_freeLook 0 or a view
set by a script turn otherwise, and that axis stops until a tic with motion
turns as told again; m_smooth above 1 (an average of past motion) stops both.
And the view must be the player's eye, not a camera somewhere else.
*/
static idAngles		lookAngles;		// the player's view angles after the last tic
static bool			lookValid;		// lookAngles are the player's
static int			lookFollows;	// D3E_LOOK_*: the axes the tics with motion turned as told
static int			lookBits;		// lookFollows while the view is the player's eye
// the cvars it reads, as of the last tic: look_ahead runs on the host's thread
// beside the worker's frames (THE GAME'S OWN THREAD), where the cvars are not its
static bool			lookScalesOk;
static float		lookYawScale, lookPitchScale, lookPitchLo = -89.0f, lookPitchHi = 89.0f;
// the counts the tics have taken, all told (API 29, look_ahead_from): a scene
// carries them as of its tic, so the host's turn can count what tics after it took
static double		lookTaken[2];

#define LOOK_MIN_TURN	0.02f		// degrees: less is no test (an angle's short is 0.0055)

// the degrees one count turns the view, as idUsercmdGenLocal::MouseMove turns it
static bool LookScales( float &yawScale, float &pitchScale ) {
	if ( cvarSystem->GetCVarInteger( "m_smooth" ) > 1 ) {
		return false;
	}
	const float sens = cvarSystem->GetCVarFloat( "sensitivity" );
	const int invert = cvarSystem->GetCVarInteger( "m_invertLook" );
	yawScale = -cvarSystem->GetCVarFloat( "m_yaw" ) * sens * ( ( invert & 2 ) ? -1.0f : 1.0f );
	pitchScale = cvarSystem->GetCVarFloat( "m_pitch" ) * sens * ( ( invert & 1 ) ? -1.0f : 1.0f );
	return true;
}

// idPlayer::UpdateViewAngles' pitch limits (game cvars; +-89 without a game)
static void LookPitchLimits( float &lo, float &hi ) {
	lo = cvarSystem->GetCVarFloat( "pm_minviewpitch" );
	hi = cvarSystem->GetCVarFloat( "pm_maxviewpitch" );
	if ( !( lo < hi ) ) {
		lo = -89.0f;
		hi = 89.0f;
	}
}

// after a frame that ran the game's tics: did they turn the view as the
// motion they took said?
static void LookAfterTic( void ) {
	MouseLock lock;		// look_ahead reads it on the host's thread
	const float givenX = lookGivenX, givenY = lookGivenY;
	lookGivenX = lookGivenY = 0.0f;
	lookTaken[0] += givenX;
	lookTaken[1] += givenY;
	lookBits = 0;
	idAngles now( 0.0f, 0.0f, 0.0f );
	if ( !gameEdit || !gameEdit->PlayerIsValid() ) {
		lookValid = false;
		lookFollows = 0;
		D3E_SetLook( 0, now.ToFloatPtr(), lookTaken );
		return;
	}
	gameEdit->PlayerGetViewAngles( now );

	float yawScale, pitchScale;
	lookScalesOk = LookScales( yawScale, pitchScale );
	lookYawScale = yawScale;
	lookPitchScale = pitchScale;
	LookPitchLimits( lookPitchLo, lookPitchHi );
	if ( !lookScalesOk ) {
		lookFollows = 0;
	} else if ( lookValid ) {
		const float wantYaw = givenX * yawScale;
		if ( idMath::Fabs( wantYaw ) > LOOK_MIN_TURN ) {
			const float err = idMath::AngleDelta( now.yaw, lookAngles.yaw ) - wantYaw;
			if ( idMath::Fabs( err ) <= LOOK_MIN_TURN + 0.02f * idMath::Fabs( wantYaw ) ) {
				lookFollows |= D3E_LOOK_YAW;
			} else {
				lookFollows &= ~D3E_LOOK_YAW;
			}
		}
		const float wantPitch = givenY * pitchScale;
		if ( idMath::Fabs( wantPitch ) > LOOK_MIN_TURN ) {
			float lo, hi;
			LookPitchLimits( lo, hi );
			const float pitch = idMath::ClampFloat( lo, hi, lookAngles.pitch + wantPitch );
			const float err = now.pitch - pitch;
			if ( idMath::Fabs( err ) <= LOOK_MIN_TURN + 0.02f * idMath::Fabs( wantPitch ) ) {
				lookFollows |= D3E_LOOK_PITCH;
			} else {
				lookFollows &= ~D3E_LOOK_PITCH;
			}
		}
	}
	lookAngles = now;
	lookValid = true;

	// the view is the player's eye: near it, looking about where he looks (the
	// bob, the kicks and a step's smoothing move it a little)
	const d3e_scene_t *s = D3E_GetScene();
	if ( lookFollows && s && s->has_view ) {
		idVec3 eye;
		gameEdit->PlayerGetEyePosition( eye );
		const idVec3 org( s->view.origin[0], s->view.origin[1], s->view.origin[2] );
		const idVec3 fwd( s->view.axis[0][0], s->view.axis[0][1], s->view.axis[0][2] );
		if ( ( org - eye ).LengthSqr() < 48.0f * 48.0f && fwd * now.ToForward() > 0.866f ) {
			lookBits = lookFollows;
		}
	}
	D3E_SetLook( lookBits, now.ToFloatPtr(), lookTaken );
}

/*
==============================================================================

THE ENTRY POINTS (inc/doom3/d3engine.h)

==============================================================================
*/

// a thread's error reported on the main thread: shuts down and unwinds (d3eFatal)
static void ReportThreadError( void ) {
	bool errored = false;
	char text[4096];

	EnterCriticalSection( &printCrit );
	if ( threadErrored ) {
		idStr::Copynz( text, threadErrorText, sizeof( text ) );
		threadErrored = false;
		errored = true;
	}
	LeaveCriticalSection( &printCrit );

	if ( errored ) {
		common->FatalError( "%s", text );
	}
}

// an idException that got all the way out (common->Error outside a frame)
static void Fatal( const char *text ) {
	idStr::Copynz( fatalText, text, sizeof( fatalText ) );
	engineState = ENGINE_DEAD;
}

/*
===============================================================================
BURN DELAY (d3e_burnDelay; the host's d3_burn_delay). Matt, 2026-12-02: "before
the imp bodies burn up I think there needs to be a slight delay so it doesn't
happen right as soon as they hit the floor". A dead monster burns its def's
"burnaway" seconds after its death animation is done
(script/ai_monster_base.script state_Dead: preBurn, wait, burn - the time of
death into shaderParm 7 and its burn particles, burn_imp's smoke, glow and
embers - then 3 s, then remove), the imp's 0.5. The scripts are not changed (a
savegame holds their checksum); the defs are: every entity def's "burnaway"
above 0 gets d3e_burnDelay seconds more, so the burn's picture, its smoke and
embers and the body's going all come that much later together. The def's own
value and the one given it are kept in "q2rtx_burnaway" ("<own> <given>"): a
def that inherits a patched one inherits that key and the given value, and is
not raised twice; one that sets its own burnaway no longer matches the given
value, and is raised from its own. Every def is parsed the first frame, before
any map: a map's monsters are spawned from their defs as it loads, the defs'
keys copied into each, so a def patched later would miss them. Defs parsed
later (reloadDecls) are patched within PATCH_BURN_FRAMES. A new delay is on
the defs at once and on the monsters spawned from then on; one already spawned
keeps its own (its spawnArgs, saved with it).

THE TEXT TOO (2026-12-05). Matt, admin: "the imps are burning away instantly
even though I set the time to 2 seconds". The patched dicts lasted one map. A
def a map uses is referenced during its load, which clears the def's
parsedOutsideLevelLoad (DeclManager.cpp FindType); the next map's
BeginLevelLoad (Session.cpp ExecuteMapChange) purges every def without it, and
the map's spawns parse them again FROM THEIR TEXT - the imp's own "burnaway"
".5" - before this pass runs again. So the first map after a start had the
delay and every later one had Doom 3's. Now the def's text is patched as well:
its own "burnaway" value is replaced by the given one, followed by the
"q2rtx_burnaway" pair, so a parse after a purge makes the very dict the patch
makes (the marker inherited by its children too, so none is raised twice).
Purge keeps the text (MakeDefault leaves textSource), SetText changes it in
memory only, and the decl checksum it also changes is read by multiplayer
alone (AsyncClient/AsyncServer). A def's text is read again only on the first
pass, a new delay, or when its length is not the one last seen (reloadDecls
put the file's back).
===============================================================================
*/
static idCVar d3e_burnDelay( "d3e_burnDelay", "1", CVAR_SYSTEM | CVAR_FLOAT,
	"seconds added to every def's \"burnaway\": how much later than Doom 3 a dead monster burns away (0 = as Doom 3)" );
#define PATCH_BURN_FRAMES	120
static int burnFrames = -1;		// frames since the last pass, -1 before the first
static idList<int> burnTextLength;	// by def index: its text's length when last read, -1 never

// the def's own "burnaway" in its text, raised to own + delay (THE TEXT TOO)
static void PatchBurnText( idDecl *decl, float delay ) {
	const int length = decl->GetTextLength();
	if ( length <= 0 ) {
		return;
	}
	idList<char> buffer;
	buffer.SetNum( length + 1 );
	char *text = buffer.Ptr();
	decl->GetText( text );
	text[length] = '\0';

	idLexer src;
	src.LoadMemory( text, length, decl->GetName() );
	src.SetFlags( DECL_LEXER_FLAGS | LEXFL_NOERRORS | LEXFL_NOWARNINGS );
	if ( !src.SkipUntilString( "{" ) ) {
		return;
	}

	int burnStart = -1, burnEnd = -1;	// its own last "burnaway"'s value
	int markStart = -1, markEnd = -1;	// a "q2rtx_burnaway" pair: from the token before it to its value's end
	idStr burnValue, markValue;
	idToken key, value;
	while ( 1 ) {
		const int before = src.GetFileOffset();
		if ( !src.ReadToken( &key ) || !key.Icmp( "}" ) ) {
			break;
		}
		if ( key.type != TT_STRING ) {
			return;		// not a def as idDeclEntityDef reads one
		}
		const int afterKey = src.GetFileOffset();
		if ( !src.ReadToken( &value ) ) {
			return;
		}
		if ( !key.Icmp( "burnaway" ) ) {
			int start = afterKey;
			while ( start < length && ( text[start] == ' ' || text[start] == '\t' || text[start] == '\r' || text[start] == '\n' ) ) {
				start++;
			}
			burnStart = start;
			burnEnd = src.GetFileOffset();
			burnValue = value;
		} else if ( !key.Icmp( "q2rtx_burnaway" ) ) {
			markStart = before;
			markEnd = src.GetFileOffset();
			markValue = value;
		}
	}
	if ( burnStart < 0 || burnEnd <= burnStart || burnEnd > length ) {
		return;		// no burnaway of its own: it inherits one, raised in its parent's text
	}
	// the value as written, nothing else: a quoted string or a bare number
	const int written = burnEnd - burnStart;
	if ( !( ( text[burnStart] == '"' && text[burnEnd - 1] == '"' && written == burnValue.Length() + 2 ) ||
	        ( text[burnStart] != '"' && written == burnValue.Length() ) ) ) {
		return;
	}

	const float now = atof( burnValue.c_str() );
	float own = now, given = -1.0f;
	if ( markStart >= 0 && sscanf( markValue.c_str(), "%f %f", &own, &given ) == 2 && idMath::Fabs( now - given ) > 0.001f ) {
		own = now;		// the file's own value again (reloadDecls), under an old marker
	} else if ( markStart < 0 ) {
		own = now;
	}
	if ( own <= 0.0f ) {
		return;
	}
	const float want = own + delay;
	if ( markStart >= 0 && idMath::Fabs( now - want ) <= 0.001f && idMath::Fabs( given - want ) <= 0.001f ) {
		return;
	}

	// the edits from the end back, so the earlier offsets hold: the old
	// marker goes, the value becomes the given one and the marker after it
	idStr patched( text );
	const idStr raised = va( "\"%g\" \"q2rtx_burnaway\" \"%g %g\"", want, own, want );
	if ( markStart >= burnEnd ) {	// after it - the one this writes starts right at its value's end
		patched = patched.Left( markStart ) + patched.Mid( markEnd, patched.Length() - markEnd );
	}
	patched = patched.Left( burnStart ) + raised + patched.Mid( burnEnd, patched.Length() - burnEnd );
	if ( markStart >= 0 && markEnd <= burnStart ) {
		patched = patched.Left( markStart ) + patched.Mid( markEnd, patched.Length() - markEnd );
	}
	decl->SetText( patched.c_str() );
}

static void PatchBurnDelays( void ) {
	const bool first = burnFrames < 0;
	if ( !first && !d3e_burnDelay.IsModified() && ++burnFrames < PATCH_BURN_FRAMES ) {
		return;
	}
	burnFrames = 0;
	d3e_burnDelay.ClearModified();
	const float delay = Max( d3e_burnDelay.GetFloat(), 0.0f );
	const int num = declManager->GetNumDecls( DECL_ENTITYDEF );
	// THE TEXT TOO: every def's text on the first pass and on a new delay,
	// otherwise only one whose text is not the length last seen
	static float textDelay = -1.0f;
	if ( first ) {
		burnTextLength.Clear();
	}
	const bool rereadText = first || idMath::Fabs( delay - textDelay ) > 0.0001f;
	textDelay = delay;
	for ( int i = burnTextLength.Num(); i < num; i++ ) {
		burnTextLength.Append( -1 );
	}
	int patched = 0;
	for ( int i = 0; i < num; i++ ) {
		const idDecl *decl = declManager->DeclByIndex( DECL_ENTITYDEF, i, first );
		if ( !decl ) {
			continue;
		}
		if ( rereadText || decl->GetTextLength() != burnTextLength[i] ) {
			PatchBurnText( const_cast<idDecl *>( decl ), delay );
			burnTextLength[i] = decl->GetTextLength();
		}
		if ( decl->GetState() != DS_PARSED ) {
			continue;
		}
		idDict &dict = const_cast<idDeclEntityDef *>( static_cast<const idDeclEntityDef *>( decl ) )->dict;
		const float now = dict.GetFloat( "burnaway", "0" );
		float own = now, given = -1.0f;
		const idKeyValue *kv = dict.FindKey( "q2rtx_burnaway" );
		if ( kv && sscanf( kv->GetValue().c_str(), "%f %f", &own, &given ) == 2 && idMath::Fabs( now - given ) > 0.001f ) {
			own = now;		// its own burnaway, under an inherited key
		}
		if ( own <= 0.0f ) {
			continue;
		}
		const float want = own + delay;
		if ( kv && idMath::Fabs( now - want ) <= 0.001f && idMath::Fabs( given - want ) <= 0.001f ) {
			continue;
		}
		dict.SetFloat( "burnaway", want );
		dict.Set( "q2rtx_burnaway", va( "%g %g", own, want ) );
		patched++;
	}
	if ( patched && first ) {
		common->Printf( "Burn delay: %d entity defs burn %g s later (d3e_burnDelay)\n", patched, delay );
	}
}

static int d3e_init( int argc, const char **argv ) {
	if ( engineState != ENGINE_OFF ) {
		Fatal( "d3engine: init called twice" );
		return D3E_FATAL;
	}

	if ( !printCritReady ) {
		InitializeCriticalSection( &printCrit );
		printCritReady = true;
	}

	Win_InitTime();
	Sys_SetPhysicalWorkMemory( 192 << 20, 1024 << 20 );
	win32.hInstance = GetModuleHandle( NULL );

	// no abort/retry/fail errors, keeping the host's other modes (GetErrorMode
	// is Vista's, and dhewm3 builds for XP)
	UINT errorMode = SetErrorMode( 0 );
	SetErrorMode( errorMode | SEM_FAILCRITICALERRORS );

	/* The engine's own SDL (common->Init starts it, video included, for its
	   event queue) gets the dummy video driver: it never makes a window. The
	   variable is the process's, so it is put back as soon as SDL has read
	   it - the host's SDL must not see it at a later vid_restart. */
	char oldDriver[256];
	DWORD oldLen = GetEnvironmentVariable( "SDL_VIDEODRIVER", oldDriver, sizeof( oldDriver ) );
	SetEnvironmentVariable( "SDL_VIDEODRIVER", "dummy" );
	/* Nor does it touch the gamepads: Raw Input takes a device class for ONE
	   window per process, so its registration would take the pads from the
	   host's SDL. The host forwards its own input (d3e_input). */
	SetEnvironmentVariable( "SDL_JOYSTICK_RAWINPUT", "0" );
	SetEnvironmentVariable( "SDL_JOYSTICK_HIDAPI", "0" );
	SetEnvironmentVariable( "SDL_XINPUT_ENABLED", "0" );

	engineState = ENGINE_RUNNING;
	burnFrames = -1;	// BURN DELAY: every def parsed again, the first frame
	int result = D3E_RUNNING;
	try {
		common->Init( argc, (char **)argv );
		D3E_GuiSizeScrollbars();	// before the startup map (buffered, run by the first frame)
	} catch ( d3eFatal & ) {
		result = D3E_FATAL;
	} catch ( d3eQuit & ) {
		result = D3E_QUIT;
	} catch ( idException &e ) {
		Fatal( e.error );
		result = D3E_FATAL;
	}

	SetEnvironmentVariable( "SDL_VIDEODRIVER", oldLen && oldLen < sizeof( oldDriver ) ? oldDriver : NULL );
	SetEnvironmentVariable( "SDL_JOYSTICK_RAWINPUT", NULL );
	SetEnvironmentVariable( "SDL_JOYSTICK_HIDAPI", NULL );
	SetEnvironmentVariable( "SDL_XINPUT_ENABLED", NULL );
	FlushHeldText();
	return result;
}

void Com_UpdateTicNumber();     // framework/Common.cpp: the 60 Hz tic clock

static int EngineResult( void ) {
	return engineState == ENGINE_RUNNING ? D3E_RUNNING : engineState == ENGINE_QUIT ? D3E_QUIT : D3E_FATAL;
}

/*
THE GAME'S OWN THREAD (API version 28; the host's d3_thread). Matt,
2026-12-04: "Let's work on threading the code and see if we can get the CPU
performance better." His profiler (Reflex on): the GPU idle waiting for the
CPU, the game's frame 4.65 ms on average and 7.24 in the frame shown; Reflex
off, frames past 16.7 ms whenever a tic landed in them - the engine's tic
2.86 ms on average and up to 31.5 - and 321 of 528 frames running every one
of 8.5 s's ~510 tics, many of them two at once. Each tic ran inside the
host's frame, on its thread, in whichever frame came after it was due.

With it on, the engine's frames run on a thread of their own, each as soon as
its tic is due by the engine's own 60 Hz clock (EngineNextTic), holding
engineCrit while it runs. The host's thread never runs a tic: frame() renews
a lease the game runs under (RUN_LEASE_MS; hold() ends it at once, when the
host stops the game) and hands over what the worker printed. Between the
worker's frames the host holds the engine (sync) to read the scene and copy
what it keeps of it; every call into the engine from the host's thread takes
engineCrit too (EngineLock), waiting while a frame runs. The mouse has its
own lock (the motion held for the tics), commands a queue the worker drains.
A map the worker loads holds the host in frame() showing its loading screen,
as a load in frame() did (DeliverLoading). Off: frame() runs the engine's
frame on the host's thread, as before.
*/
#define RUN_LEASE_MS	100.0	// the game runs this long after the host's last frame()

static HANDLE			workerThread;
static HANDLE			workerWake;		// a lease, a hold or the end: the worker looks again
static volatile LONG	workerStop;
static volatile double	runUntilMS;		// Sys_MillisecondsPrecise: the lease's end
#define QUEUED_COMMANDS	16384
static char				queuedCommands[QUEUED_COMMANDS];	// queueCrit: host commands for the worker's next frame
static int				queuedLength;

// the host's commands to the engine (engine thread, engineCrit held)
static void DrainCommands( void ) {
	static char text[QUEUED_COMMANDS];
	EnterCriticalSection( &queueCrit );
	memcpy( text, queuedCommands, queuedLength + 1 );
	queuedLength = 0;
	queuedCommands[0] = 0;
	LeaveCriticalSection( &queueCrit );
	if ( text[0] && engineState == ENGINE_RUNNING ) {
		cmdSystem->BufferCommandText( CMD_EXEC_APPEND, text );
	}
}

/*
===============================================================================
THE ARCADE MACHINE (d3e_arcade; the host's d3_arcade, client/arcade.c). Matt,
2026-12-09: "the arcade machine is still making super turbo turkey puncher
music during play and while not playing. Can we not play the super turbo
turkey puncher music if a quake game is selected". With a Quake game chosen
for Mars City's cabinet - mars_city1's func_static_4311, arcade_machine.lwo
with guis/marscity/sttp.gui - Doom 3's own sounds for it are off:
  - the speaker at it, speaker_95 looping turkey_music_loop, stopped, after
    every tic (a game loaded brings its sound back with the sound world);
  - its screen never taken by the player's focus, as a pickup's is not
    ("inv_item", game/Player.cpp UpdateFocus), so its GUI never activates:
    no "Super Turbo Turkey Puncher" voice (its onActivate), no punches (its
    clicks, which the host takes anyway), and no Doom 3 pointer drawn over
    the Quake picture on it.
Back to 0, both as they were: "inv_item" 0, and the speaker started again (a
speaker's UpdateChangeableSpawnArgs starts it when it is not playing). Each
is checked by its keys before it is touched: another map's entity of that
name is left alone. Spawn args are set by the game's own code
(EntityChangeSpawnArgs): an idDict's strings live in its module's pool.
===============================================================================
*/
static idCVar d3e_arcade( "d3e_arcade", "0", CVAR_SYSTEM | CVAR_BOOL,
	"Mars City's arcade machine plays a game of the host's: its own music, voice and pointer off" );
static idCVar d3e_arcadePlay( "d3e_arcadePlay", "0", CVAR_SYSTEM | CVAR_BOOL,
	"the player has the arcade machine (its game has the keyboard and mouse): Doom 3's crosshair off" );

static void ArcadeAfterTic( void ) {
	if ( !gameEdit || !gameEdit->PlayerIsValid() ) {
		return;
	}
	idEntity *cabinet = gameEdit->FindEntity( "func_static_4311" );
	const idDict *cabinetArgs = cabinet ? gameEdit->EntityGetSpawnArgs( cabinet ) : NULL;
	if ( !cabinetArgs || idStr::Icmp( cabinetArgs->GetString( "gui" ), "guis/marscity/sttp.gui" ) != 0 ) {
		return;
	}
	idEntity *speaker = gameEdit->FindEntity( "speaker_95" );
	const idDict *speakerArgs = speaker ? gameEdit->EntityGetSpawnArgs( speaker ) : NULL;
	if ( !speakerArgs || idStr::FindText( speakerArgs->GetString( "s_shader" ), "turkey_music_loop", false ) < 0 ) {
		speaker = NULL;
	}

	const bool quiet = d3e_arcade.GetBool();
	const bool isQuiet = cabinetArgs->GetBool( "inv_item" );
	if ( quiet ) {
		if ( !isQuiet ) {
			idDict args;
			args.Set( "inv_item", "1" );
			gameEdit->EntityChangeSpawnArgs( cabinet, &args );
		}
		if ( speaker ) {
			gameEdit->EntityStopSound( speaker );
		}
	} else if ( isQuiet ) {
		idDict args;
		args.Set( "inv_item", "0" );
		gameEdit->EntityChangeSpawnArgs( cabinet, &args );
		if ( speaker ) {
			idDict speakerCopy( *speakerArgs );		// (the game copies from it: not its own)
			gameEdit->EntityUpdateChangeableSpawnArgs( speaker, &speakerCopy );
		}
	}
}

// one pass of the engine's main loop: a tic, when one has come (the last
// scene stands otherwise: Sys_SleepUntilPrecise)
static void RunEngineFrame( void ) {
	try {
		FlushHeldText();
		ReportThreadError();
		{
			MouseLock lock;
			if ( !onWorker ) {
				mouseFrameMS = Sys_MillisecondsPrecise();	// the host read the mouse before this
			}
			if ( !d3e_mousePace.GetBool() && ( numMouseSpans || mouseCarryX != 0.0f || mouseCarryY != 0.0f ) ) {
				GiveMouseMotion( 0.0 );
			}
		}
		DrainCommands();
		D3E_MenuTrim();
		PatchBurnDelays();		// before a map this frame may load spawns its monsters
		int tic = com_ticNumber;
		Com_UpdateTicNumber();
		if ( com_ticNumber != tic || tic == 0 ) {
			{
				// the mouse as it had moved by the newest tic's start (MOUSE PACING)
				MouseLock lock;
				GiveMouseMotion( tic == 0 || nextTicMS == 0.0 ? 0.0 : EngineNextTic() - TicLengthMS() );
			}
			D3E_BeginScene();
			D3E_AnchorHud();
			D3E_ArcadeCrosshair( d3e_arcadePlay.GetBool() );
			const double ticStart = nextTicMS == 0.0 ? Sys_MillisecondsPrecise() : EngineNextTic() - TicLengthMS();
			noTicWait = true;
			common->Frame();
			noTicWait = false;
			LookAfterTic();
			ArcadeAfterTic();
			// how late after its tic the scene is done: the host draws that much
			// behind (THE GAME'S OWN THREAD)
			D3E_SetSceneLate( (float)( Sys_MillisecondsPrecise() - ticStart ) );
		}
		FlushHeldText();
		ReportThreadError();
	} catch ( d3eFatal & ) {
	} catch ( d3eQuit & ) {
	} catch ( idException &e ) {
		Fatal( e.error );
	}
	noTicWait = false;
}

static DWORD WINAPI WorkerMain( LPVOID ) {
	onWorker = true;
	while ( !workerStop ) {
		const double now = Sys_MillisecondsPrecise();
		if ( engineState != ENGINE_RUNNING || now >= runUntilMS ) {
			WaitForSingleObject( workerWake, 5 );
			continue;
		}
		// to the tic: on the event (a hold or the end wakes it), the last
		// part of a millisecond yielding
		const double wait = ( nextTicMS == 0.0 ? now : EngineNextTic() ) - now;
		if ( wait >= 1.0 ) {
			WaitForSingleObject( workerWake, (DWORD)wait );
			continue;
		}
		if ( wait > 0.05 ) {
			SwitchToThread();
			continue;
		}
		const int ticBefore = com_ticNumber;
		bool ran = false;
		EnterCriticalSection( &engineCrit );
		if ( !workerStop && engineState == ENGINE_RUNNING && Sys_MillisecondsPrecise() < runUntilMS ) {
			RunEngineFrame();
			ran = true;
		}
		LeaveCriticalSection( &engineCrit );
		// no tic after all (its clock a little behind ours, a dropped frame):
		// a millisecond before it looks again, not a spin
		if ( ran && com_ticNumber == ticBefore ) {
			WaitForSingleObject( workerWake, 1 );
		}
		// a map its frame loaded is up: the host stops waiting
		if ( workerLoading ) {
			workerLoading = false;
			SetEvent( loadEvent );
		}
	}
	return 0;
}

// the worker ends after the frame it is in (a map's load: when that is done)
static int syncDepth;		// host thread: d3e_sync's holds
static void StopWorker( void ) {
	// the host's own hold let go first: the worker may be waiting for it
	while ( syncDepth > 0 ) {
		syncDepth--;
		LeaveCriticalSection( &engineCrit );
	}
	if ( workerThread ) {
		workerStop = 1;
		SetEvent( workerWake );
		WaitForSingleObject( workerThread, INFINITE );
		CloseHandle( workerThread );
		workerThread = NULL;
	}
	threaded = false;
	workerLoading = false;
	runUntilMS = 0.0;
	if ( engineState == ENGINE_RUNNING ) {
		DrainCommands();
	}
	FlushHeldText();
}

// the host's frame with the worker on: the game runs a while longer
static int ThreadedFrame( void ) {
	if ( engineState == ENGINE_RUNNING ) {
		{
			MouseLock lock;
			mouseFrameMS = Sys_MillisecondsPrecise();	// the host read the mouse before this
		}
		runUntilMS = Sys_MillisecondsPrecise() + RUN_LEASE_MS;
		SetEvent( workerWake );
		// a map the worker loads: shown from here until it is up
		while ( workerLoading && engineState == ENGINE_RUNNING ) {
			DeliverLoading();
			FlushHeldText();
			runUntilMS = Sys_MillisecondsPrecise() + RUN_LEASE_MS;
			WaitForSingleObject( loadEvent, 30 );
		}
		DeliverLoading();
	}
	// (another thread's error is the worker's to report: a fatal one shuts the
	// engine down, which must not happen beside its frame)
	FlushHeldText();
	return EngineResult();
}

static int d3e_frame( void ) {
	if ( threaded ) {
		return ThreadedFrame();
	}
	if ( engineState == ENGINE_QUIT ) {
		return D3E_QUIT;
	}
	if ( engineState != ENGINE_RUNNING ) {
		return D3E_FATAL;
	}
	RunEngineFrame();
	FlushHeldText();
	return EngineResult();
}

// API 28: the engine's frames on the worker (1) or in frame() (0)
static void d3e_threaded( int on ) {
	if ( ( on != 0 ) == threaded || !locksReady ) {
		return;
	}
	if ( !on ) {
		StopWorker();
		return;
	}
	if ( engineState != ENGINE_RUNNING ) {
		return;
	}
	workerStop = 0;
	runUntilMS = 0.0;
	workerLoading = false;
	threaded = true;	// before it runs: the host's calls lock from now on
	workerThread = CreateThread( NULL, 0, WorkerMain, NULL, 0, NULL );
	if ( !workerThread ) {
		threaded = false;
	}
}

// API 28: the host holds the engine between the worker's frames (1), or not
// while one runs (0, wait 0); off, the engine is the host's anyway
static int d3e_sync( int wait ) {
	if ( !threaded ) {
		return 1;
	}
	if ( wait ) {
		EnterCriticalSection( &engineCrit );
	} else if ( !TryEnterCriticalSection( &engineCrit ) ) {
		return 0;
	}
	syncDepth++;
	DrainCommands();
	FlushHeldText();
	return 1;
}

static void d3e_unsync( void ) {
	if ( syncDepth > 0 ) {
		syncDepth--;
		LeaveCriticalSection( &engineCrit );
	}
}

// API 28: the game stops after the frame the worker is in (the host stopped it)
static void d3e_hold( void ) {
	runUntilMS = 0.0;
}

static void d3e_command( const char *text ) {
	if ( engineState != ENGINE_RUNNING || !text ) {
		return;
	}
	if ( threaded ) {
		// the worker's next frame takes it, or the host's next sync
		const int len = (int)strlen( text );
		EnterCriticalSection( &queueCrit );
		if ( queuedLength + len < QUEUED_COMMANDS ) {
			memcpy( queuedCommands + queuedLength, text, len + 1 );
			queuedLength += len;
		}
		LeaveCriticalSection( &queueCrit );
		return;
	}
	cmdSystem->BufferCommandText( CMD_EXEC_APPEND, text );
}

static const char *d3e_error( void ) {
	return fatalText;
}

#ifdef D3E_OPENAL_END_THREADS
// OpenAL's WASAPI message thread ends: running, it kept this DLL loaded past the
// host's FreeLibrary (d3engine.cmake THE MESSAGE THREAD ENDS)
extern "C" void d3e_openal_end_threads( void );
#endif

static void d3e_shutdown( void ) {
	// the worker first: the frame it is in done (THE GAME'S OWN THREAD)
	StopWorker();
	// the GUI screens' workers first: they read the engine's images
	D3E_GuiShutdown();
	if ( engineState == ENGINE_RUNNING ) {
		try {
			common->Shutdown();
		} catch ( d3eFatal & ) {
		} catch ( d3eQuit & ) {
		} catch ( idException &e ) {
			Fatal( e.error );
		}
		if ( engineState == ENGINE_RUNNING ) {
			engineState = ENGINE_QUIT;
		}
		timeEndPeriod( 1 );
	}
	FlushHeldText();
#ifdef D3E_OPENAL_END_THREADS
	// after common->Shutdown: its sound closed its OpenAL device
	d3e_openal_end_threads();
#endif
}

static const d3e_scene_t *d3e_scene( void ) {
	EngineLock lock;	// threaded: read it only inside sync
	return D3E_GetScene();
}

/*
Input from the host (d3engine.h INPUT), made into the SDL events this SDL
would have had from a window and put on its queue (SDL_PushEvent copies the
event): sys/events.cpp - dhewm3's, unchanged - turns them into Doom 3's key,
char and mouse events and polls on the next frame.

A key goes as the SDL keycode the engine maps (mapkey) plus the scancode it
reads first for the digits and the console key; letters and digits get their
scancodes from the US layout, as the engine's own keyboard would.
*/
static SDL_Keycode d3e_keycode( int key ) {
	static const struct { int key; SDL_Keycode sym; } specials[] = {
		{ D3E_K_BACKSPACE, SDLK_BACKSPACE }, { D3E_K_TAB, SDLK_TAB }, { D3E_K_ENTER, SDLK_RETURN },
		{ D3E_K_PAUSE, SDLK_PAUSE }, { D3E_K_ESCAPE, SDLK_ESCAPE }, { D3E_K_SPACE, SDLK_SPACE },
		{ D3E_K_DEL, SDLK_DELETE },
		{ D3E_K_UPARROW, SDLK_UP }, { D3E_K_DOWNARROW, SDLK_DOWN },
		{ D3E_K_LEFTARROW, SDLK_LEFT }, { D3E_K_RIGHTARROW, SDLK_RIGHT },
		{ D3E_K_ALT, SDLK_LALT }, { D3E_K_CTRL, SDLK_LCTRL }, { D3E_K_SHIFT, SDLK_LSHIFT },
		{ D3E_K_INS, SDLK_INSERT }, { D3E_K_PGDN, SDLK_PAGEDOWN }, { D3E_K_PGUP, SDLK_PAGEUP },
		{ D3E_K_HOME, SDLK_HOME }, { D3E_K_END, SDLK_END }, { D3E_K_CAPSLOCK, SDLK_CAPSLOCK },
		{ D3E_K_KP_HOME, SDLK_KP_7 }, { D3E_K_KP_UPARROW, SDLK_KP_8 }, { D3E_K_KP_PGUP, SDLK_KP_9 },
		{ D3E_K_KP_LEFTARROW, SDLK_KP_4 }, { D3E_K_KP_5, SDLK_KP_5 }, { D3E_K_KP_RIGHTARROW, SDLK_KP_6 },
		{ D3E_K_KP_END, SDLK_KP_1 }, { D3E_K_KP_DOWNARROW, SDLK_KP_2 }, { D3E_K_KP_PGDN, SDLK_KP_3 },
		{ D3E_K_KP_ENTER, SDLK_KP_ENTER }, { D3E_K_KP_INS, SDLK_KP_0 }, { D3E_K_KP_DEL, SDLK_KP_PERIOD },
		{ D3E_K_KP_SLASH, SDLK_KP_DIVIDE }, { D3E_K_KP_MINUS, SDLK_KP_MINUS },
		{ D3E_K_KP_PLUS, SDLK_KP_PLUS }, { D3E_K_KP_MULTIPLY, SDLK_KP_MULTIPLY },
	};
	for ( size_t i = 0; i < sizeof( specials ) / sizeof( specials[0] ); i++ ) {
		if ( specials[i].key == key ) {
			return specials[i].sym;
		}
	}
	if ( key >= D3E_K_F1 && key < D3E_K_F1 + 12 ) {
		return SDLK_F1 + ( key - D3E_K_F1 );
	}
	if ( key > 32 && key < 127 ) {
		return ( key >= 'A' && key <= 'Z' ) ? key - 'A' + 'a' : key;
	}
	return SDLK_UNKNOWN;
}

static SDL_Scancode d3e_scancode( SDL_Keycode sym ) {
	if ( sym >= 'a' && sym <= 'z' ) {
		return (SDL_Scancode)( SDL_SCANCODE_A + ( sym - 'a' ) );
	}
	if ( sym >= '1' && sym <= '9' ) {
		return (SDL_Scancode)( SDL_SCANCODE_1 + ( sym - '1' ) );
	}
	if ( sym == '0' ) {
		return SDL_SCANCODE_0;
	}
	if ( sym == '`' ) {
		return SDL_SCANCODE_GRAVE;
	}
	return SDL_GetScancodeFromKey( sym );
}

static void d3e_input( const d3e_input_t *in ) {
	if ( engineState != ENGINE_RUNNING || !in ) {
		return;
	}
	SDL_Event ev;
	memset( &ev, 0, sizeof( ev ) );

	switch ( in->type ) {
	case D3E_INPUT_MOUSE: {
		// the worker gives the held motion to its tics (THE GAME'S OWN THREAD)
		MouseLock lock;
		if ( d3e_mousePace.GetBool() ) {
			HoldMouseMotion( in->dx, in->dy );
			return;
		}
		ev.type = SDL_MOUSEMOTION;
		ev.motion.xrel = in->dx;
		ev.motion.yrel = in->dy;
		lookGivenX += in->dx;	// on the queue for the next tic (LOOK AHEAD)
		lookGivenY += in->dy;
		SDL_PushEvent( &ev );
		return;
	}

	case D3E_INPUT_CHAR:
		if ( in->ch <= 0 || in->ch > 255 ) {
			return;
		}
		ev.type = SDL_TEXTINPUT;
		if ( in->ch < 128 ) {
			ev.text.text[0] = (char)in->ch;
		} else {    // Latin-1 as UTF-8
			ev.text.text[0] = (char)( 0xc0 | ( in->ch >> 6 ) );
			ev.text.text[1] = (char)( 0x80 | ( in->ch & 0x3f ) );
		}
		break;

	case D3E_INPUT_KEY:
		if ( in->key == D3E_K_MWHEELUP || in->key == D3E_K_MWHEELDOWN ) {
			if ( !in->down ) {
				return;
			}
			ev.type = SDL_MOUSEWHEEL;
			ev.wheel.y = in->key == D3E_K_MWHEELUP ? 1 : -1;
			break;
		}
		if ( in->key >= D3E_K_MOUSE1 && in->key <= D3E_K_MOUSE5 ) {
			static const Uint8 buttons[5] = { SDL_BUTTON_LEFT, SDL_BUTTON_RIGHT, SDL_BUTTON_MIDDLE, SDL_BUTTON_X1, SDL_BUTTON_X2 };
			ev.type = in->down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
			ev.button.button = buttons[in->key - D3E_K_MOUSE1];
			ev.button.state = in->down ? SDL_PRESSED : SDL_RELEASED;
			ev.button.clicks = 1;
			break;
		}
		{
			SDL_Keycode sym = d3e_keycode( in->key );
			if ( sym == SDLK_UNKNOWN ) {
				return;
			}
			ev.type = in->down ? SDL_KEYDOWN : SDL_KEYUP;
			ev.key.state = in->down ? SDL_PRESSED : SDL_RELEASED;
			ev.key.keysym.sym = sym;
			ev.key.keysym.scancode = d3e_scancode( sym );
		}
		break;

	default:
		return;
	}
	SDL_PushEvent( &ev );
}

static float d3e_next_tic( void ) {
	EngineLock lock;	// the worker's tic clock
	if ( nextTicMS == 0.0 ) {
		return 0.0f;
	}
	return (float)( EngineNextTic() - Sys_MillisecondsPrecise() );
}

static int d3e_escape( void ) {
	if ( engineState != ENGINE_RUNNING || !game ) {
		return 0;
	}
	EngineLock lock;
	int handled = 0;
	try {
		idUserInterface *gui = NULL;
		handled = game->HandleESC( &gui ) == ESC_IGNORE;
	} catch ( d3eFatal & ) {
	} catch ( d3eQuit & ) {
	} catch ( idException &e ) {
		Fatal( e.error );
	}
	FlushHeldText();
	return handled;
}

/* The host stopped running the game (its menu, console, pause) or started
   again. The game's sounds play on by themselves - the async thread mixes them
   - so the world being heard pauses, as Doom 3's own save and hitch do
   (Session.cpp); only a pause this made is undone. */
static bool hostPausedSound;

static void d3e_pause( int paused ) {
	if ( engineState != ENGINE_RUNNING || !soundSystem ) {
		return;
	}
	EngineLock lock;
	idSoundWorld *sw = soundSystem->GetPlayingSoundWorld();
	if ( paused ) {
		if ( sw && !sw->IsPaused() ) {
			sw->Pause();
			hostPausedSound = true;
		}
	} else if ( hostPausedSound ) {
		hostPausedSound = false;
		if ( sw && sw->IsPaused() ) {
			sw->UnPause();
		}
	}
}

// a picture of a view the host drew (d3e_scene.cpp, API version 9)
void D3E_ShotDone( int id, const unsigned char *rgba, int width, int height );

static void d3e_shot_done( int id, const unsigned char *rgba, int width, int height ) {
	if ( engineState != ENGINE_RUNNING ) {
		return;
	}
	EngineLock lock;
	D3E_ShotDone( id, rgba, width, height );
}

/* Doom 3's own menus (d3e_menu.cpp, API version 10): the main menu opened
   or closed, and the pointer over one. A menu reads the mouse as absolute
   positions on its 640 x 480 screen (sys/events.cpp: SE_MOUSE_ABS, scaled by
   a window size this engine has none of - so taken as they come). */
static void d3e_menu( int open ) {
	if ( engineState != ENGINE_RUNNING ) {
		return;
	}
	EngineLock lock;
	try {
		D3E_MenuOpen( open != 0 );
	} catch ( d3eFatal & ) {
	} catch ( d3eQuit & ) {
	} catch ( idException &e ) {
		Fatal( e.error );
	}
	FlushHeldText();
}

static void d3e_cursor( float x, float y, int drawn ) {
	if ( engineState != ENGINE_RUNNING ) {
		return;
	}
	D3E_MenuCursorDrawn( drawn != 0 );
	SDL_Event ev;
	memset( &ev, 0, sizeof( ev ) );
	ev.type = SDL_MOUSEMOTION;
	// Doom 3's virtual screen, 640 x 480
	ev.motion.x = x < 0.0f ? 0 : x > 639.0f ? 639 : (int)x;
	ev.motion.y = y < 0.0f ? 0 : y > 479.0f ? 479 : (int)y;
	SDL_PushEvent( &ev );
}

/* Where an entity of the map is now (API version 19): the game's own answer
   through its editor interface (idGameEdit::FindEntity, EntityGetOrigin,
   EntityGetAxis) - a light bound to a lift or a skull moves with it, and the
   client rides its light with it. Matt, 2026-11-29: "I need to be able to
   edit those bound lights". */
static int d3e_entity_place( const char *name, float origin[3], float axis[3][3] ) {
	if ( engineState != ENGINE_RUNNING || !gameEdit || !name || !name[0] || !origin || !axis ) {
		return 0;
	}
	EngineLock lock;
	idEntity *ent = gameEdit->FindEntity( name );
	if ( !ent ) {
		return 0;
	}
	idVec3 org;
	idMat3 ax;
	gameEdit->EntityGetOrigin( ent, org );
	gameEdit->EntityGetAxis( ent, ax );
	for ( int r = 0; r < 3; r++ ) {
		origin[r] = org[r];
		for ( int c = 0; c < 3; c++ ) {
			axis[r][c] = ax[r][c];
		}
	}
	return 1;
}

// the main menu's button the host takes (d3e_menu.cpp OPTIONS IS Q2RTX'S)
int D3E_MenuButtonAt( float x, float y );

static int d3e_menu_button( float x, float y ) {
	if ( engineState != ENGINE_RUNNING ) {
		return D3E_MENU_BUTTON_NONE;
	}
	EngineLock lock;
	int button = D3E_MENU_BUTTON_NONE;
	try {
		button = D3E_MenuButtonAt( x, y );
	} catch ( d3eFatal & ) {
	} catch ( d3eQuit & ) {
	} catch ( idException &e ) {
		Fatal( e.error );
	}
	return button;
}

// the floor under a point (API 23): the world's collision model, as the game's
// own clip traces it (idClip::TranslationWorld: model 0)
static int d3e_floor_below( const float point[3], float depth, float hit[3], float normal[3] ) {
	if ( engineState != ENGINE_RUNNING || !collisionModelManager || !point || !hit || !normal || !( depth > 0.0f ) ) {
		return 0;
	}
	EngineLock lock;
	int found = 0;
	try {
		trace_t tr;
		memset( &tr, 0, sizeof( tr ) );
		tr.fraction = 1.0f;		// untouched when there is no map
		const idVec3 start( point[0], point[1], point[2] );
		const idVec3 end( point[0], point[1], point[2] - depth );
		collisionModelManager->Translation( &tr, start, end, NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
		if ( tr.fraction < 1.0f ) {
			for ( int i = 0; i < 3; i++ ) {
				hit[i] = tr.endpos[i];
				normal[i] = tr.c.normal[i];
			}
			found = 1;
		}
	} catch ( d3eFatal & ) {
	} catch ( d3eQuit & ) {
	} catch ( idException &e ) {
		Fatal( e.error );
	}
	return found;
}

// how far the map lets gas go along each direction (API 31, THE BFG'S BLAST
// AS FLOW in the host's client/doom3.c): point traces through the world's
// collision model as floor_below's, all of them under the one lock
static int d3e_reach( const float start[3], const float ( *dirs )[3], int count, float distance, float *reach ) {
	if ( engineState != ENGINE_RUNNING || !collisionModelManager || !start || !dirs || !reach || count <= 0 ||
		 !( distance > 0.0f ) ) {
		return 0;
	}
	EngineLock lock;
	int done = 0;
	try {
		const idVec3 from( start[0], start[1], start[2] );
		for ( int i = 0; i < count; i++ ) {
			trace_t tr;
			memset( &tr, 0, sizeof( tr ) );
			tr.fraction = 1.0f;		// untouched when there is no map
			const idVec3 to = from + idVec3( dirs[i][0], dirs[i][1], dirs[i][2] ) * distance;
			collisionModelManager->Translation( &tr, from, to, NULL, mat3_identity, CONTENTS_SOLID, 0, vec3_origin, mat3_identity );
			reach[i] = idMath::ClampFloat( 0.0f, 1.0f, tr.fraction ) * distance;
		}
		done = 1;
	} catch ( d3eFatal & ) {
	} catch ( d3eQuit & ) {
	} catch ( idException &e ) {
		Fatal( e.error );
	}
	return done;
}

// how far the motion the game has not taken will turn the view (API 27,
// LOOK AHEAD): held for the next tic, parts of a count, and on its queue -
// and, for the scene the host draws (API 29, `taken` its look_taken, `pitch`
// its view pitch), what the tics after that scene took: the engine's thread
// can run one between the host's sync() and its drawing, and that tic's
// motion is then in neither the drawn view nor what is still to take (the
// view fell short by it and caught up a scene later - "juttery" panning)
static int d3e_look_ahead_from( const double taken[2], float pitch, float turn[2] ) {
	if ( !turn ) {
		return 0;
	}
	turn[0] = turn[1] = 0.0f;
	MouseLock lock;		// the worker's tics take the motion and set the look
	if ( engineState != ENGINE_RUNNING || !lookBits || !lookScalesOk ) {
		return 0;
	}
	const float yawScale = lookYawScale, pitchScale = lookPitchScale;
	float x = mouseCarryX + lookGivenX, y = mouseCarryY + lookGivenY;
	for ( int i = 0; i < numMouseSpans; i++ ) {
		x += mouseSpans[i].dx;
		y += mouseSpans[i].dy;
	}
	if ( taken ) {
		// what the tics since that scene took; nothing for a scene from
		// before a restart or a long way back (a second's hard turn is some
		// thousands of counts)
		const double sx = lookTaken[0] - taken[0], sy = lookTaken[1] - taken[1];
		if ( idMath::Fabs( (float)sx ) < 100000.0f && idMath::Fabs( (float)sy ) < 100000.0f ) {
			x += (float)sx;
			y += (float)sy;
		}
	} else {
		pitch = lookAngles.pitch;
	}
	if ( lookBits & D3E_LOOK_YAW ) {
		turn[0] = x * yawScale;
	}
	if ( lookBits & D3E_LOOK_PITCH ) {
		turn[1] = idMath::ClampFloat( lookPitchLo, lookPitchHi, pitch + y * pitchScale ) - pitch;
	}
	return lookBits;
}

// the turn from the newest scene (API 27)
static int d3e_look_ahead( float turn[2] ) {
	return d3e_look_ahead_from( NULL, 0.0f, turn );
}

static const d3e_export_t d3eExport = {
	D3E_API_VERSION,
	d3e_init,
	d3e_frame,
	d3e_command,
	d3e_error,
	d3e_shutdown,
	d3e_scene,
	d3e_input,
	d3e_escape,
	d3e_next_tic,
	d3e_pause,
	d3e_shot_done,
	d3e_menu,
	d3e_cursor,
	d3e_entity_place,
	d3e_menu_button,
	d3e_floor_below,
	d3e_look_ahead,
	d3e_threaded,
	d3e_sync,
	d3e_unsync,
	d3e_hold,
	d3e_look_ahead_from,
	d3e_reach
};

extern "C" __declspec(dllexport) const d3e_export_t *D3E_GetAPI( const d3e_import_t *import ) {
	if ( !import || import->api_version != D3E_API_VERSION ) {
		return NULL;
	}
	host = import;
	if ( !locksReady ) {
		// THE GAME'S OWN THREAD's locks, before any entry point can take one
		InitializeCriticalSection( &engineCrit );
		InitializeCriticalSection( &mouseCrit );
		InitializeCriticalSection( &queueCrit );
		workerWake = CreateEvent( NULL, FALSE, FALSE, NULL );
		loadEvent = CreateEvent( NULL, FALSE, FALSE, NULL );
		locksReady = workerWake && loadEvent;
	}
	return &d3eExport;
}
