/*
Copyright (C) 2013 Andrey Nazarov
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

//
// video.c
//

#include "shared/shared.h"
#include "common/cvar.h"
#include "common/common.h"
#include "common/files.h"
#include "common/zone.h"
#include "client/client.h"
#include "client/input.h"
#include "client/keys.h"
#include "client/ui.h"
#include "client/video.h"
#include "refresh/refresh.h"
#include "system/system.h"
#include "res/q2pro.xbm"
#include <SDL.h>

#ifdef _WINDOWS
#include <ShellScalingAPI.h>

typedef HRESULT(__stdcall *PFN_SetProcessDpiAwareness_t)(_In_ PROCESS_DPI_AWARENESS value);
PFN_SetProcessDpiAwareness_t PFN_SetProcessDpiAwareness = NULL;
HMODULE h_ShCoreDLL = 0;
#endif

SDL_Window       *sdl_window;
static vidFlags_t       sdl_flags;

extern cvar_t* vid_display;
extern cvar_t* vid_displaylist;

/*
===============================================================================

OPENGL STUFF

===============================================================================
*/

#if REF_GL

static SDL_GLContext    *sdl_context;

static void vsync_changed(cvar_t *self)
{
    if (SDL_GL_SetSwapInterval(!!self->integer) < 0) {
        Com_EPrintf("Couldn't set swap interval %d: %s\n", self->integer, SDL_GetError());
    }
}

static void VID_SDL_GL_SetAttributes(void)
{
    int colorbits = Cvar_ClampInteger(
        Cvar_Get("gl_colorbits", "0", CVAR_REFRESH), 0, 32);
    int depthbits = Cvar_ClampInteger(
        Cvar_Get("gl_depthbits", "0", CVAR_REFRESH), 0, 32);
    int stencilbits = Cvar_ClampInteger(
        Cvar_Get("gl_stencilbits", "8", CVAR_REFRESH), 0, 8);
    int multisamples = Cvar_ClampInteger(
        Cvar_Get("gl_multisamples", "0", CVAR_REFRESH), 0, 32);

    if (colorbits == 0)
        colorbits = 24;

    if (depthbits == 0)
        depthbits = colorbits > 16 ? 24 : 16;

    if (depthbits < 24)
        stencilbits = 0;

    if (colorbits > 16) {
        SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
        SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
        SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    } else {
        SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 5);
        SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 5);
        SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 5);
    }

    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, depthbits);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, stencilbits);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

    if (multisamples > 1) {
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, multisamples);
    }

#if USE_GLES
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
#endif
}

void *VID_GetProcAddr(const char *sym)
{
    return SDL_GL_GetProcAddress(sym);
}

#endif

/*
===============================================================================

SOFTWARE RENDERER PRESENT

The software renderer draws each frame in system memory and hands it over
here. An SDL_Renderer streaming texture carries it to the window: one upload
and a copy on the GPU, vsync from the swap chain, and no scaling - the texture
is always the size of the window.

===============================================================================
*/

static SDL_Renderer     *sdl_renderer;
static SDL_Texture      *sdl_texture;
static int              sdl_texture_w, sdl_texture_h;

static void sw_vsync_changed(cvar_t *self)
{
    if (sdl_renderer && SDL_RenderSetVSync(sdl_renderer, !!self->integer) < 0) {
        Com_EPrintf("Couldn't set vsync %d: %s\n", self->integer, SDL_GetError());
    }
}

static bool VID_SDL_CreateRenderer(void)
{
#ifdef _WINDOWS
    // SDL2 tries Direct3D 9 first; 11 has the flip-model swap chain
    SDL_SetHintWithPriority(SDL_HINT_RENDER_DRIVER, "direct3d11", SDL_HINT_DEFAULT);
#endif
    SDL_SetHintWithPriority(SDL_HINT_RENDER_SCALE_QUALITY, "nearest", SDL_HINT_DEFAULT);

    cvar_t *cvar_vsync = Cvar_Get("vid_vsync", "0", CVAR_ARCHIVE);
    cvar_vsync->flags &= ~CVAR_REFRESH; // in case the RTX renderer has marked it as REFRESH

    Uint32 flags = SDL_RENDERER_ACCELERATED;
    if (cvar_vsync->integer)
        flags |= SDL_RENDERER_PRESENTVSYNC;

    sdl_renderer = SDL_CreateRenderer(sdl_window, -1, flags);
    if (!sdl_renderer) {
        Com_WPrintf("Couldn't create an accelerated SDL renderer: %s\n", SDL_GetError());
        sdl_renderer = SDL_CreateRenderer(sdl_window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!sdl_renderer) {
        Com_EPrintf("Couldn't create SDL renderer: %s\n", SDL_GetError());
        return false;
    }

    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(sdl_renderer, &info) == 0)
        Com_Printf("...presenting through SDL %s\n", info.name);

    cvar_vsync->changed = sw_vsync_changed;
    return true;
}

static void VID_SDL_DestroyRenderer(void)
{
    if (sdl_texture) {
        SDL_DestroyTexture(sdl_texture);
        sdl_texture = NULL;
    }
    if (sdl_renderer) {
        SDL_DestroyRenderer(sdl_renderer);
        sdl_renderer = NULL;
    }
    sdl_texture_w = sdl_texture_h = 0;
}

void VID_PresentSoftware(const void *pixels, int pitch, int width, int height)
{
    // the arcade machine's Quake II (client/arcade.c): to its host, no window
    if (CL_ArcadeChild()) {
        CL_ArcadeChildPresent(pixels, pitch, width, height);
        return;
    }

    if (!sdl_renderer)
        return;

    if (!sdl_texture || sdl_texture_w != width || sdl_texture_h != height) {
        if (sdl_texture)
            SDL_DestroyTexture(sdl_texture);
        sdl_texture = SDL_CreateTexture(sdl_renderer, SDL_PIXELFORMAT_RGB888,
                                        SDL_TEXTUREACCESS_STREAMING, width, height);
        if (!sdl_texture) {
            Com_EPrintf("Couldn't create %dx%d SDL texture: %s\n", width, height, SDL_GetError());
            sdl_texture_w = sdl_texture_h = 0;
            return;
        }
        sdl_texture_w = width;
        sdl_texture_h = height;
    }

    SDL_UpdateTexture(sdl_texture, NULL, pixels, pitch);
    SDL_RenderCopy(sdl_renderer, sdl_texture, NULL, NULL);
    SDL_RenderPresent(sdl_renderer);
}

/*
===============================================================================

VIDEO

===============================================================================
*/

static void VID_SDL_ModeChanged(void)
{
    int width, height;
    void *pixels;
    int rowbytes;

    SDL_GetWindowSize(sdl_window, &width, &height);

    Uint32 flags = SDL_GetWindowFlags(sdl_window);
    if (flags & SDL_WINDOW_FULLSCREEN)
        sdl_flags |= QVF_FULLSCREEN;
    else
        sdl_flags &= ~QVF_FULLSCREEN;

    pixels = NULL;
    rowbytes = 0;

    R_ModeChanged(width, height, sdl_flags, rowbytes, pixels);
    SCR_ModeChanged();
}

static void VID_SDL_SetMode(void)
{
    Uint32 flags;
    vrect_t rc;
    int freq;

    if (vid_fullscreen->integer) {
        // move the window onto the selected display
        SDL_Rect display_bounds;
        SDL_GetDisplayBounds(vid_display->integer, &display_bounds);
        SDL_SetWindowPosition(sdl_window, display_bounds.x, display_bounds.y);

        if (VID_GetFullscreen(&rc, &freq, NULL)) {
            SDL_DisplayMode mode = {
                .format         = SDL_PIXELFORMAT_UNKNOWN,
                .w              = rc.width,
                .h              = rc.height,
                .refresh_rate   = freq,
                .driverdata     = NULL
            };
            SDL_SetWindowDisplayMode(sdl_window, &mode);
            flags = SDL_WINDOW_FULLSCREEN;
        } else {
            flags = SDL_WINDOW_FULLSCREEN_DESKTOP;
        }
    } else {
        if (VID_GetGeometry(&rc)) {
            SDL_SetWindowSize(sdl_window, rc.width, rc.height);
            SDL_SetWindowPosition(sdl_window, rc.x, rc.y);
        }
        flags = 0;
    }

    SDL_SetWindowFullscreen(sdl_window, flags);
}

void VID_SetMode(void)
{
    // no window (the arcade machine's Quake II): no mode to set
    if (!sdl_window)
        return;
    VID_SDL_SetMode();
    VID_SDL_ModeChanged();
}

void VID_BeginFrame(void)
{
}

void VID_EndFrame(void)
{
#if USE_REF == REF_GL
    SDL_GL_SwapWindow(sdl_window);
#elif USE_REF == REF_VKPT
	/* subsystem does it itself */
#else
    SDL_UpdateWindowSurface(sdl_window);
#endif
}

void VID_FatalShutdown(void)
{
    SDL_SetWindowGrab(sdl_window, SDL_FALSE);
    SDL_SetRelativeMouseMode(SDL_FALSE);
    SDL_ShowCursor(SDL_ENABLE);
    SDL_Quit();
}

char *VID_GetClipboardData(void)
{
    // returned data must be Z_Free'd
    char *text = SDL_GetClipboardText();
    char *copy = Z_CopyString(text);
    SDL_free(text);
    return copy;
}

void VID_SetClipboardData(const char *data)
{
    SDL_SetClipboardText(data);
}

void VID_UpdateGamma(const byte *table)
{
    Uint16 ramp[256];
    int i;

    if (sdl_flags & QVF_GAMMARAMP) {
        for (i = 0; i < 256; i++) {
            ramp[i] = table[i] << 8;
        }
        SDL_SetWindowGammaRamp(sdl_window, ramp, ramp, ramp);
    }
}

static int VID_SDL_InitSubSystem(void)
{
    int ret;

    if (SDL_WasInit(SDL_INIT_VIDEO))
        return 0;

    ret = SDL_InitSubSystem(SDL_INIT_VIDEO);
    if (ret == -1)
        Com_EPrintf("Couldn't initialize SDL video: %s\n", SDL_GetError());

    return ret;
}

static int VID_SDL_EventFilter(void *userdata, SDL_Event *event)
{
    // SDL uses relative time, we need absolute
    event->common.timestamp = Sys_Milliseconds();
    return 1;
}

static void VID_GetDisplayList(void)
{
    int num_displays = SDL_GetNumVideoDisplays();
    int string_size = 0;
    int max_display_name_length = 0;

    for (int display = 0; display < num_displays; display++)
    {
        int len = strlen(SDL_GetDisplayName(display));
        max_display_name_length = max(max_display_name_length, len);
        string_size += 12 + len;
    }
    
    string_size += 1;
    max_display_name_length += 1;

    char *display_list = Z_Malloc(string_size);
    char *display_name = Z_Malloc(max_display_name_length);
    display_list[0] = 0;

    for (int display = 0; display < num_displays; display++)
    {
        Q_strlcpy(display_name, SDL_GetDisplayName(display), max_display_name_length);

        // remove quotes from the display name to avoid weird parsing errors later
        for (char* p = display_name; *p; p++)
        {
            if (*p == '\"')
                *p = '\'';
        }

        // Append something like `"1 (Generic PnP Monitor)" 0` to the display list,
        // where the first quoted field is the UI string,
        // and the second field is the value for vid_display.
        // Add 1 to the display index because that's how Windows control panel shows the displays.
        Q_strlcat(display_list, va("\"%d (%s)\" %d ", display + 1, display_name, display), string_size);
    }

    Cvar_SetByVar(vid_displaylist, display_list, FROM_CODE);

    Z_Free(display_list);
    Z_Free(display_name);
}

char *VID_GetDefaultModeList(void)
{
    SDL_DisplayMode mode;
    size_t size, len;
    char *buf;
    int i, num_modes;

    if (VID_SDL_InitSubSystem())
        return NULL;

    Cvar_ClampInteger(vid_display, 0, SDL_GetNumVideoDisplays() - 1);

    VID_GetDisplayList();

    num_modes = SDL_GetNumDisplayModes(vid_display->integer);
    if (num_modes < 1)
        return Z_CopyString(VID_MODELIST);

    size = 8 + num_modes * 32 + 1;
    buf = Z_Malloc(size);

    len = Q_strlcpy(buf, "desktop ", size);
    for (i = 0; i < num_modes; i++) {
        if (SDL_GetDisplayMode(vid_display->integer, i, &mode) < 0)
            break;
        if (mode.refresh_rate == 0)
            continue;
        len += Q_scnprintf(buf + len, size - len, "%dx%d@%d ",
                           mode.w, mode.h, mode.refresh_rate);
    }

    if (len == 0)
        buf[0] = 0;
    else if (buf[len - 1] == ' ')
        buf[len - 1] = 0;

    return buf;
}

bool VID_Init(graphics_api_t api)
{
    // THE ARCADE MACHINE'S QUAKE II (client/arcade.c): no window. The software
    // renderer draws at the machine's screen's size, and its frames go to the
    // memory its host shares (VID_PresentSoftware)
    if (CL_ArcadeChild())
        return api == GAPI_SOFTWARE && VID_SDL_InitSubSystem() == 0 && CL_ArcadeChildVideo();

#ifdef _WINDOWS
	// Load the DLL and function dynamically to avoid exe file incompatibility with Windows 7

	if (!h_ShCoreDLL)
	{
		h_ShCoreDLL = LoadLibraryA("shcore.dll");
	}

	if (h_ShCoreDLL && !PFN_SetProcessDpiAwareness)
	{
		PFN_SetProcessDpiAwareness = (PFN_SetProcessDpiAwareness_t)GetProcAddress(h_ShCoreDLL, "SetProcessDpiAwareness");
	}

	if (PFN_SetProcessDpiAwareness)
	{
		PFN_SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
	}
#endif

	Uint32 flags = SDL_WINDOW_RESIZABLE;
	vrect_t rc;

	if (VID_SDL_InitSubSystem()) {
		return false;
	}
	
#if REF_GL
	if (api == GAPI_OPENGL)
	{
		VID_SDL_GL_SetAttributes();

        Cvar_Get("gl_driver", LIBGL, CVAR_ROM);

		flags |= SDL_WINDOW_OPENGL;
	}
#endif

	SDL_SetEventFilter(VID_SDL_EventFilter, NULL);

	if (!VID_GetGeometry(&rc)) {
		rc.x = SDL_WINDOWPOS_UNDEFINED;
		rc.y = SDL_WINDOWPOS_UNDEFINED;
	}

	if (api == GAPI_VULKAN)
	{
		flags |= SDL_WINDOW_VULKAN;
	}

	sdl_window = SDL_CreateWindow(PRODUCT, rc.x, rc.y, rc.width, rc.height, flags);

	if (!sdl_window) {
		Com_EPrintf("Couldn't create SDL window: %s\n", SDL_GetError());
		return false;
	}

	SDL_SetWindowMinimumSize(sdl_window, 320, 240);

	uint32_t icon_rgb[q2icon_height][q2icon_width];
	for (int y = 0; y < q2icon_height; y++)
	{
		for (int x = 0; x < q2icon_height; x++)
		{
			byte b = q2icon_bits[(y * q2icon_width + x) / 8];
			if ((b >> (x & 7)) & 1)
				icon_rgb[y][x] = 0xFF7AB632; // NVIDIA green color
			else
				icon_rgb[y][x] = 0x00000000;
		}
	}

    SDL_Surface *icon = SDL_CreateRGBSurfaceFrom(icon_rgb, q2icon_width, q2icon_height, 32, q2icon_width * sizeof(uint32_t), 0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000);
    if (icon) {
        SDL_SetWindowIcon(sdl_window, icon);
        SDL_FreeSurface(icon);
    }

    VID_SDL_SetMode();

    if (api == GAPI_SOFTWARE && !VID_SDL_CreateRenderer())
        goto fail;

#if REF_GL
	if (api == GAPI_OPENGL)
	{
		sdl_context = SDL_GL_CreateContext(sdl_window);
		if (!sdl_context) {
			Com_EPrintf("Couldn't create OpenGL context: %s\n", SDL_GetError());
			goto fail;
		}

		cvar_t *cvar_vsync = Cvar_Get("vid_vsync", "0", CVAR_ARCHIVE);
		cvar_vsync->changed = vsync_changed;
		cvar_vsync->flags &= ~CVAR_REFRESH; // in case the RTX renderer has marked it as REFRESH
		vsync_changed(cvar_vsync);
	}
#endif

    // only the GL renderer drives the gamma ramp, and only its menu shows this
    cvar_t *vid_hwgamma = Cvar_Get("vid_hwgamma", "0", CVAR_REFRESH);
    if (vid_hwgamma->integer && api == GAPI_OPENGL) {
        Uint16  gamma[3][256];

        if (SDL_GetWindowGammaRamp(sdl_window, gamma[0], gamma[1], gamma[2]) == 0 &&
            SDL_SetWindowGammaRamp(sdl_window, gamma[0], gamma[1], gamma[2]) == 0) {
            Com_Printf("...enabling hardware gamma\n");
            sdl_flags |= QVF_GAMMARAMP;
        } else {
            Com_Printf("...hardware gamma not supported\n");
            Cvar_Reset(vid_hwgamma);
        }
    }

    VID_SetMode();

    /* Explicitly set an "active" state to ensure at least one frame is displayed.
       Required for Wayland (on Fedora 36/GNOME/NVIDIA driver 510.68.02/SDL 2.0.22) -
       without that, we never get a window event and thus the activation state sticks
       at ACT_MINIMIZED, never rendering anything. */
    CL_Activate(ACT_RESTORED);

    return true;

fail:
	VID_Shutdown();
	return false;
}

void VID_Shutdown(void)
{
    VID_SDL_DestroyRenderer();
#if REF_GL
    if (sdl_context) {
        SDL_GL_DeleteContext(sdl_context);
        sdl_context = NULL;
    }
#endif
    if (sdl_window) {
        SDL_DestroyWindow(sdl_window);
        sdl_window = NULL;
    }
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    sdl_flags = 0;
}

/*
==========================================================================

EVENTS

==========================================================================
*/

static void window_event(SDL_WindowEvent *event)
{
    Uint32 flags = SDL_GetWindowFlags(sdl_window);
    active_t active;
    vrect_t rc;

    switch (event->event) {
    case SDL_WINDOWEVENT_MINIMIZED:
    case SDL_WINDOWEVENT_RESTORED:
    case SDL_WINDOWEVENT_ENTER:
    case SDL_WINDOWEVENT_LEAVE:
    case SDL_WINDOWEVENT_FOCUS_GAINED:
    case SDL_WINDOWEVENT_FOCUS_LOST:
        if (flags & (SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_MOUSE_FOCUS)) {
            active = ACT_ACTIVATED;
        } else if (flags & SDL_WINDOW_MINIMIZED) {
            active = ACT_MINIMIZED;
        } else {
            active = ACT_RESTORED;
        }
        CL_Activate(active);
        break;

    case SDL_WINDOWEVENT_MOVED:
        if (!(flags & SDL_WINDOW_FULLSCREEN)) {
            SDL_GetWindowSize(sdl_window, &rc.width, &rc.height);
            rc.x = event->data1;
            rc.y = event->data2;
            VID_SetGeometry(&rc);
        }
        break;

    case SDL_WINDOWEVENT_RESIZED:
        if (!(flags & SDL_WINDOW_FULLSCREEN)) {
            SDL_GetWindowPosition(sdl_window, &rc.x, &rc.y);
            rc.width = event->data1;
            rc.height = event->data2;
            VID_SetGeometry(&rc);
        }
        VID_SDL_ModeChanged();
        break;
    }
}

static const byte scantokey[128] = {
//  0               1               2               3               4               5               6                   7
//  8               9               A               B               C               D               E                   F
    0,              0,              0,              0,              'a',            'b',            'c',                'd',            // 0
    'e',            'f',            'g',            'h',            'i',            'j',            'k',                'l',
    'm',            'n',            'o',            'p',            'q',            'r',            's',                't',            // 1
    'u',            'v',            'w',            'x',            'y',            'z',            '1',                '2',
    '3',            '4',            '5',            '6',            '7',            '8',            '9',                '0',            // 2
    K_ENTER,        K_ESCAPE,       K_BACKSPACE,    K_TAB,          K_SPACE,        '-',            '=',                '[',
    ']',            '\\',           0,              ';',            '\'',           '`',            ',',                '.',            // 3
    '/' ,           K_CAPSLOCK,     K_F1,           K_F2,           K_F3,           K_F4,           K_F5,               K_F6,
    K_F7,           K_F8,           K_F9,           K_F10,          K_F11,          K_F12,          K_PRINTSCREEN,      K_SCROLLOCK,    // 4
    K_PAUSE,        K_INS,          K_HOME,         K_PGUP,         K_DEL,          K_END,          K_PGDN,             K_RIGHTARROW,
    K_LEFTARROW,    K_DOWNARROW,    K_UPARROW,      K_NUMLOCK,      K_KP_SLASH,     K_KP_MULTIPLY,  K_KP_MINUS,         K_KP_PLUS,      // 5
    K_KP_ENTER,     K_KP_END,       K_KP_DOWNARROW, K_KP_PGDN,      K_KP_LEFTARROW, K_KP_5,         K_KP_RIGHTARROW,    K_KP_HOME,
    K_KP_UPARROW,   K_KP_PGUP,      K_KP_INS,       K_KP_DEL,       K_102ND,        0,              0,                  0,              // 6
    0,              0,              0,              0,              0,              0,              0,                  0,
    0,              0,              0,              0,              0,              0,              K_MENU,             0,              // 7
    K_LCTRL,        K_LSHIFT,       K_LALT,         K_LWINKEY,      K_RCTRL,        K_RSHIFT,       K_RALT,             K_RWINKEY,      // E
};

static void key_event(SDL_KeyboardEvent *event)
{
    byte result;

    if(event->keysym.sym < 127)
      result = event->keysym.sym; // direct mapping of ascii
    else if (event->keysym.scancode >= 224 && event->keysym.scancode < 224 + 8)
      result = scantokey[event->keysym.scancode - 104];
    else if (event->keysym.scancode > 0x30)
      result = scantokey[event->keysym.scancode];
    else result = 0;

    if (result == 0) {
        Com_DPrintf("%s: unknown scancode %d\n", __func__, event->keysym.scancode);
        return;
    }

    if (result == K_LALT || result == K_RALT)
        Key_Event(K_ALT, event->state, event->timestamp);
    else if (result == K_LCTRL || result == K_RCTRL)
        Key_Event(K_CTRL, event->state, event->timestamp);
    else if (result == K_LSHIFT || result == K_RSHIFT)
        Key_Event(K_SHIFT, event->state, event->timestamp);

    Key_Event(result, event->state, event->timestamp);
}

static void mouse_button_event(SDL_MouseButtonEvent *event)
{
    unsigned key;

    switch (event->button) {
    case SDL_BUTTON_LEFT:
        key = K_MOUSE1;
        break;
    case SDL_BUTTON_RIGHT:
        key = K_MOUSE2;
        break;
    case SDL_BUTTON_MIDDLE:
        key = K_MOUSE3;
        break;
    case SDL_BUTTON_X1:
        key = K_MOUSE4;
        break;
    case SDL_BUTTON_X2:
        key = K_MOUSE5;
        break;
    default:
        Com_DPrintf("%s: unknown button %d\n", __func__, event->button);
        return;
    }

    Key_Event(key, event->state, event->timestamp);
}

static void mouse_wheel_event(SDL_MouseWheelEvent *event)
{
    if (event->x > 0) {
        Key_Event(K_MWHEELRIGHT, true, event->timestamp);
        Key_Event(K_MWHEELRIGHT, false, event->timestamp);
    } else if (event->x < 0) {
        Key_Event(K_MWHEELLEFT, true, event->timestamp);
        Key_Event(K_MWHEELLEFT, false, event->timestamp);
    }

    if (event->y > 0) {
        Key_Event(K_MWHEELUP, true, event->timestamp);
        Key_Event(K_MWHEELUP, false, event->timestamp);
    } else if (event->y < 0) {
        Key_Event(K_MWHEELDOWN, true, event->timestamp);
        Key_Event(K_MWHEELDOWN, false, event->timestamp);
    }
}

/*
===============================================================================

GAMEPAD

SDL's game controllers. Every pad plugged in is open; its buttons, and its
triggers past a third of their travel, are K_PAD_* key events that run their
bindings like any key. The sticks are read when the client builds a move
(input.c) and by the renderer's sun (vkpt/physical_sky.c, sun_gamepad) - both
from the pad last used.

The renderer used to open its own pad for the sun, at its start-up only, and
in vkpt_physical_sky_initialize, which the D3D12 renderer never runs: no sun
on a pad there, and none for a pad plugged in later. It reads these now.

===============================================================================
*/

#define MAX_PADS    4

static SDL_GameController   *pads[MAX_PADS];
static bool                 pad_trigger[MAX_PADS][2];
static int                  pad_active = -1;
static bool                 pad_init;

static int pad_find(SDL_JoystickID id)
{
    for (int i = 0; i < MAX_PADS; i++)
        if (pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) == id)
            return i;
    return -1;
}

static void pad_added(int device)
{
    if (!SDL_IsGameController(device) || pad_find(SDL_JoystickGetDeviceInstanceID(device)) >= 0)
        return;

    for (int i = 0; i < MAX_PADS; i++) {
        if (pads[i])
            continue;
        pads[i] = SDL_GameControllerOpen(device);
        if (!pads[i]) {
            Com_WPrintf("Couldn't open gamepad: %s\n", SDL_GetError());
            return;
        }
        pad_trigger[i][0] = pad_trigger[i][1] = false;
        Com_Printf("Gamepad connected: %s\n", SDL_GameControllerName(pads[i]));
        if (pad_active < 0)
            pad_active = i;
        return;
    }
}

static void pad_removed(SDL_JoystickID id)
{
    int i = pad_find(id);

    if (i < 0)
        return;

    Com_Printf("Gamepad disconnected: %s\n", SDL_GameControllerName(pads[i]));
    SDL_GameControllerClose(pads[i]);
    pads[i] = NULL;

    // nothing it held stays held
    for (int k = K_PAD_FIRST; k <= K_PAD_LAST; k++)
        if (Key_IsDown(k))
            Key_Event(k, false, Sys_Milliseconds());

    if (pad_active == i) {
        pad_active = -1;
        for (int j = 0; j < MAX_PADS; j++)
            if (pads[j]) {
                pad_active = j;
                break;
            }
    }
}

static void pad_button_event(SDL_ControllerButtonEvent *event)
{
    int i = pad_find(event->which);

    if (i < 0)
        return;
    pad_active = i;

    // SDL's buttons are in K_PAD_A's order, A to the touchpad
    if (event->button < K_PAD_TOUCHPAD - K_PAD_A + 1)
        Key_Event(K_PAD_A + event->button, event->state == SDL_PRESSED, event->timestamp);
}

static void pad_axis_event(SDL_ControllerAxisEvent *event)
{
    int i = pad_find(event->which);

    if (i < 0)
        return;
    if (abs(event->value) > 16000)
        pad_active = i;     // a real push, not a stick's drift

    if (event->axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || event->axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) {
        const int t = event->axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
        // down past 30%, up again under 20%
        const bool down = pad_trigger[i][t] ? event->value > 6554 : event->value > 9830;

        if (down != pad_trigger[i][t]) {
            pad_trigger[i][t] = down;
            pad_active = i;
            Key_Event(t ? K_PAD_RTRIGGER : K_PAD_LTRIGGER, down, event->timestamp);
        }
    }
}

bool VID_GamepadConnected(void)
{
    return pad_active >= 0 && pads[pad_active];
}

int VID_GamepadAxis(padAxis_t axis)
{
    if (!VID_GamepadConnected() || axis < 0 || axis >= PAD_AXIS_COUNT)
        return 0;
    return SDL_GameControllerGetAxis(pads[pad_active], (SDL_GameControllerAxis)axis);
}

static inline float rumble_clip(float a, float lo, float hi)
{
    return a < lo ? lo : a > hi ? hi : a;
}

// GAMEPAD RUMBLE (client input.c): both motors, 0..1, for (msec); a new call
// replaces what is running. False when the pad has no motors.
bool VID_GamepadRumble(float low, float high, int msec)
{
    if (!VID_GamepadConnected())
        return false;
    low = rumble_clip(low, 0, 1);
    high = rumble_clip(high, 0, 1);
    return SDL_GameControllerRumble(pads[pad_active], (Uint16)(low * 65535), (Uint16)(high * 65535),
                                    (Uint32)max(msec, 0)) == 0;
}

bool VID_GamepadButton(int button)
{
    if (!VID_GamepadConnected() || button < 0 || button >= SDL_CONTROLLER_BUTTON_MAX)
        return false;
    return SDL_GameControllerGetButton(pads[pad_active], (SDL_GameControllerButton)button);
}

/*
============
VID_PumpEvents
============
*/
void VID_PumpEvents(void)
{
    SDL_Event    event;

    // the arcade machine's Quake II (client/arcade.c): its keys, mouse and
    // orders come from its host, not a window
    if (CL_ArcadeChild()) {
        CL_ArcadeChildEvents();
        return;
    }

    // the pads already plugged in arrive as SDL_CONTROLLERDEVICEADDED
    if (!pad_init) {
        pad_init = true;
        if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) < 0)
            Com_WPrintf("Couldn't initialize SDL game controllers: %s\n", SDL_GetError());
    }

    while (SDL_PollEvent(&event)) {
        switch (event.type) {
        case SDL_QUIT:
            Com_Quit(NULL, ERR_DISCONNECT);
            break;
        case SDL_WINDOWEVENT:
            window_event(&event.window);
            break;
        case SDL_KEYDOWN:
        case SDL_KEYUP:
            key_event(&event.key);
            break;
        case SDL_MOUSEMOTION:
            UI_MouseEvent(event.motion.x, event.motion.y);
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            mouse_button_event(&event.button);
            break;
        case SDL_MOUSEWHEEL:
            mouse_wheel_event(&event.wheel);
            break;
        case SDL_CONTROLLERDEVICEADDED:
            pad_added(event.cdevice.which);
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            pad_removed(event.cdevice.which);
            break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP:
            pad_button_event(&event.cbutton);
            break;
        case SDL_CONTROLLERAXISMOTION:
            pad_axis_event(&event.caxis);
            break;
        }
    }
}

/*
===============================================================================

MOUSE

===============================================================================
*/

static bool GetMouseMotion(int *dx, int *dy)
{
    if (!SDL_GetRelativeMouseMode()) {
        return false;
    }
    SDL_GetRelativeMouseState(dx, dy);
    return true;
}

static void WarpMouse(int x, int y)
{
    SDL_WarpMouseInWindow(sdl_window, x, y);
    SDL_GetRelativeMouseState(NULL, NULL);
}

static void ShutdownMouse(void)
{
    SDL_SetWindowGrab(sdl_window, SDL_FALSE);
    SDL_SetRelativeMouseMode(SDL_FALSE);
    SDL_ShowCursor(SDL_ENABLE);
}

static bool InitMouse(void)
{
    if (!SDL_WasInit(SDL_INIT_VIDEO)) {
        return false;
    }

    Com_Printf("SDL mouse initialized.\n");
    return true;
}

static void GrabMouse(bool grab)
{
    SDL_SetWindowGrab(sdl_window, grab);
    SDL_SetRelativeMouseMode(grab && !(Key_GetDest() & KEY_MENU));
    SDL_GetRelativeMouseState(NULL, NULL);
    SDL_ShowCursor(!(sdl_flags & QVF_FULLSCREEN));
}

/*
============
VID_FillInputAPI
============
*/
// the arcade machine's Quake II: a mouse that is its host's, nothing to grab
static bool ArcadeInitMouse(void) { return true; }
static void ArcadeShutdownMouse(void) {}
static void ArcadeGrabMouse(bool grab) {}
static void ArcadeWarpMouse(int x, int y) {}

void VID_FillInputAPI(inputAPI_t *api)
{
    if (CL_ArcadeChild()) {
        api->Init = ArcadeInitMouse;
        api->Shutdown = ArcadeShutdownMouse;
        api->Grab = ArcadeGrabMouse;
        api->Warp = ArcadeWarpMouse;
        api->GetEvents = NULL;
        api->GetMotion = CL_ArcadeChildMotion;
        return;
    }

    api->Init = InitMouse;
    api->Shutdown = ShutdownMouse;
    api->Grab = GrabMouse;
    api->Warp = WarpMouse;
    api->GetEvents = NULL;
    api->GetMotion = GetMouseMotion;
}
