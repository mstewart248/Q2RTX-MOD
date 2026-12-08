/*
Copyright (C) 1997-2001 Id Software, Inc.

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

#ifndef INPUT_H
#define INPUT_H

//
// input.h -- external (non-keyboard) input devices
//

typedef struct inputAPI_s {
    bool (*Init)(void);
    void (*Shutdown)(void);
    void (*Grab)(bool grab);
    void (*Warp)(int x, int y);
    void (*GetEvents)(void);
    bool (*GetMotion)(int *dx, int *dy);
} inputAPI_t;

void VID_FillInputAPI(inputAPI_t *api);

const inputAPI_t* IN_GetAPI(void);

void IN_Frame(void);
void IN_Activate(void);
void IN_WarpMouse(int x, int y);

// gamepad (SDL game controller): the axes in SDL's own order
typedef enum {
    PAD_AXIS_LEFTX,
    PAD_AXIS_LEFTY,
    PAD_AXIS_RIGHTX,
    PAD_AXIS_RIGHTY,
    PAD_AXIS_LTRIGGER,
    PAD_AXIS_RTRIGGER,

    PAD_AXIS_COUNT
} padAxis_t;

// the platform's (unix/video.c): the last pad used, raw -32768..32767, 0 when
// there is none; a button (SDL's numbering, K_PAD_A + n) held down
bool VID_GamepadConnected(void);
int VID_GamepadAxis(padAxis_t axis);
bool VID_GamepadButton(int button);
// both motors of that pad, 0..1 (low the heavy one, high the light one), for
// (msec); a new call replaces what is running. False: no pad, or no motors
bool VID_GamepadRumble(float low, float high, int msec);

// the client's (input.c): a stick, 0 left 1 right, taken by something other
// than the game - the renderer's sun (sun_gamepad) - for this frame and the
// next few; the game then neither moves nor turns with it
void IN_GamepadClaimStick(int stick);

#endif // INPUT_H
