/*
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

#include "vkpt.h"
#include "../../client/client.h"

/*
The FreeCam system activates when the user pauses the game.
In that case, all game input is redirected into this subsystem,
which processes certain keys and mouse movement to control the 
camera position, orientation, zoom, focus, and aperture.

When the camera is moved for the first time after activating
the freecam mode, the gun is removed from the view, and the
player model is drawn in third person - through the client's
cl_photo_third_person, never by changing cl_player_model, so the
player's own setting can't be saved as third person (see client.h).
*/


static vec3_t freecam_vieworg = { 0.f };
static vec3_t freecam_start_vieworg = { 0.f };  // the player's eye when photo mode began
static vec3_t freecam_viewangles = { 0.f };
static vec3_t freecam_start_viewangles = { 0.f };  // where the player looked then
static float freecam_zoom = 1.f;
static bool freecam_keystate[6] = { 0 };
static bool freecam_active = false;
static bool freecam_moved = false;  // moved or turned since photo mode began (or since "home")

extern float autosens_x;
extern float autosens_y;
extern cvar_t *m_accel;
extern cvar_t *m_autosens;
extern cvar_t *m_pitch;
extern cvar_t *m_invert;
extern cvar_t *m_yaw;
extern cvar_t *sensitivity;
extern cvar_t *cvar_pt_dof;
extern cvar_t *cvar_pt_aperture;
extern cvar_t *cvar_pt_focus;
extern cvar_t *cvar_pt_freecam;


void vkpt_freecam_reset()
{
	if (!freecam_active)
		return;

	cl_photo_third_person = false;
	cl_photo_no_gun = false;
	freecam_active = false;
	freecam_moved = false;
}

/* Photo mode's camera back where it began: the player's eye, looking the way
   the player looked, unzoomed - the "home" button and H in 'mat author' (Matt,
   2026-11-21: "return the free camera in material mode back to the original
   position"). The player model goes again, as it is at the eye. */
void vkpt_freecam_home(void)
{
	if (!freecam_active)
		return;

	VectorCopy(freecam_start_vieworg, freecam_vieworg);
	VectorCopy(freecam_start_viewangles, freecam_viewangles);
	freecam_zoom = 1.f;
	cl_photo_third_person = false;
	freecam_moved = false;
	vkpt_reset_accumulation();
}

/* True once photo mode's camera has moved or turned (until "home"): the moment
   it goes third person - or, painting the gun in hand ('mat author'), the
   moment your own body is left out of the scene (main.c prepare_entities). */
bool vkpt_freecam_moved(void)
{
	return freecam_active && freecam_moved;
}

/* True once photo mode's camera has moved away from the player's eye. From
   then on, what the game sends about that eye - RDF_UNDERWATER and the screen
   blend (its liquid tint, damage and pickup flashes) - is no longer about the
   picture being rendered. Turning the camera without moving it keeps both. */
bool vkpt_freecam_detached(void)
{
	return freecam_active && !VectorCompare(freecam_vieworg, freecam_start_vieworg);
}

static void vkpt_freecam_mousemove(void)
{
	int dx, dy;
	float mx, my;
	float speed;

	const inputAPI_t* api = IN_GetAPI();

	if (!api->GetMotion)
		return;

	if (!api->GetMotion(&dx, &dy))
		return;

	mx = dx;
	my = dy;

	if (!mx && !my) {
		return;
	}

	/* 'mat author' (mat_author.c): the mouse moves the brush cursor, and looks
	   round only while the right button is held (Ctrl + right: zoom) - the left
	   one paints. Photo mode's own: left looks, right zooms, both roll. */
	bool look, zoom, roll;
	/* 'flow edit' (flowedit.c) opened in photo mode (Matt, 2026-12-06: "Mouse is
	   not working in flow editor. I can't move the mouse cursor"): the game's own
	   mouse code, which moves its panel's cursor, does not run while paused
	   (CL_UpdateCmd) - this does. The cursor takes the mouse; the right button
	   held looks round, as it does in play. */
	if (CL_FlowEditOpen())
	{
		if (CL_FlowEditMouse(dx, dy))
			return;
		look = true;
		zoom = roll = false;
	}
	else if (MAT_AuthorActive())
	{
		bool right = Key_IsDown(K_MOUSE2) && !MAT_AuthorMouseOverPanel();
		look = right && !Key_IsDown(K_CTRL);
		zoom = right && Key_IsDown(K_CTRL);
		roll = false;
		if (!look && !zoom)
		{
			MAT_AuthorCursorMove(mx, my);
			return;
		}
	}
	else
	{
		roll = Key_IsDown(K_MOUSE1) && Key_IsDown(K_MOUSE2);
		look = Key_IsDown(K_MOUSE1) && !roll;
		zoom = Key_IsDown(K_MOUSE2) && !roll;
	}

	if (roll)
	{
		mx *= sensitivity->value;
		freecam_viewangles[ROLL] += m_yaw->value * mx;
	}
	else if (look)
	{
		Cvar_ClampValue(m_accel, 0, 1);

		speed = sqrtf(mx * mx + my * my);
		speed = sensitivity->value + speed * m_accel->value;

		mx *= speed;
		my *= speed;

		if (m_autosens->integer) {
			mx *= cl.fov_x * autosens_x;
			my *= cl.fov_y * autosens_y;
		}

		mx /= freecam_zoom;
		my /= freecam_zoom;

		freecam_viewangles[YAW] -= m_yaw->value * mx;
		freecam_viewangles[PITCH] += m_pitch->value * my * (m_invert->integer ? -1.f : 1.f);

		freecam_viewangles[PITCH] = max(-90.f, min(90.f, freecam_viewangles[PITCH]));
	}
	else if (zoom)
	{
		freecam_zoom *= powf(0.5f, my * m_pitch->value * 0.1f);
		freecam_zoom = max(0.5f, min(20.f, freecam_zoom));
	}
}

void vkpt_freecam_update(float frame_time)
{
	// 'mat author' flies the camera whatever pt_freecam says
	if (cl_paused->integer != 2 || !sv_paused->integer || (!cvar_pt_freecam->integer && !MAT_AuthorActive()))
	{
		vkpt_freecam_reset();
		return;
	}

	if (!freecam_active)
	{
		VectorCopy(vkpt_refdef.fd->vieworg, freecam_vieworg);
		VectorCopy(vkpt_refdef.fd->vieworg, freecam_start_vieworg);
		VectorCopy(vkpt_refdef.fd->viewangles, freecam_viewangles);
		VectorCopy(vkpt_refdef.fd->viewangles, freecam_start_viewangles);
		freecam_zoom = 1.f;
		freecam_active = true;
		freecam_moved = false;
	}

	vec3_t prev_vieworg;
	vec3_t prev_viewangles;
	VectorCopy(freecam_vieworg, prev_vieworg);
	VectorCopy(freecam_viewangles, prev_viewangles);
	float prev_zoom = freecam_zoom;

	vec3_t velocity = { 0.f };
	if (freecam_keystate[0]) velocity[0] += 1.f;
	if (freecam_keystate[1]) velocity[0] -= 1.f;
	if (freecam_keystate[2]) velocity[1] += 1.f;
	if (freecam_keystate[3]) velocity[1] -= 1.f;
	if (freecam_keystate[4]) velocity[2] += 1.f;
	if (freecam_keystate[5]) velocity[2] -= 1.f;

	if (Key_IsDown(K_SHIFT))
		VectorScale(velocity, 5.f, velocity);
	else if (Key_IsDown(K_CTRL))
		VectorScale(velocity, 0.1f, velocity);

	vec3_t forward, right, up;
	AngleVectors(freecam_viewangles, forward, right, up);
	float speed = 100.f;
	VectorMA(freecam_vieworg, velocity[0] * frame_time * speed, forward, freecam_vieworg);
	VectorMA(freecam_vieworg, velocity[1] * frame_time * speed, right, freecam_vieworg);
	VectorMA(freecam_vieworg, velocity[2] * frame_time * speed, up, freecam_vieworg);

	vkpt_freecam_mousemove();

	VectorCopy(freecam_vieworg, vkpt_refdef.fd->vieworg);
	VectorCopy(freecam_viewangles, vkpt_refdef.fd->viewangles);
	vkpt_refdef.fd->fov_x = RAD2DEG(atanf(tanf(DEG2RAD(vkpt_refdef.fd->fov_x) * 0.5f) / freecam_zoom)) * 2.f;
	vkpt_refdef.fd->fov_y = RAD2DEG(atanf(tanf(DEG2RAD(vkpt_refdef.fd->fov_y) * 0.5f) / freecam_zoom)) * 2.f;

	if (!VectorCompare(freecam_vieworg, prev_vieworg) || !VectorCompare(freecam_viewangles, prev_viewangles))
	{
		freecam_moved = true;
		vkpt_reset_accumulation();
	}

	/* Third person once the camera has moved - "nothing" stays nothing: that
	   player asked for no model at all. Not while 'mat author' paints the gun in
	   hand (MAT_AuthorEditingGun): first person keeps the gun where the eye was,
	   for the camera to fly round, and leaves the body to the viewer-model pass,
	   which prepare_entities then skips. Decided every frame, so picking another
	   material goes third person again, and picking the gun's brings it back. */
	const bool editing_gun = MAT_AuthorEditingGun();
	const bool third_person = freecam_moved
		&& cl_player_model->integer != CL_PLAYER_MODEL_DISABLED
		&& !editing_gun;
	if (third_person != cl_photo_third_person)
	{
		cl_photo_third_person = third_person;
		vkpt_reset_accumulation();
	}

	/* No gun once the camera has moved off the eye, but while it is being
	   painted (client.h NO GUN IN PHOTO MODE). Until then photo mode is the
	   first-person view and keeps the gun in hand (Matt, 2026-12-11: "the view
	   model disappears when I go into photo mode. it should only disappear when
	   I move the camera out of the first person view"; on 12-02 it went the
	   moment photo mode opened). "home" puts the camera back and the gun with
	   it. The client's entities for this frame are already made, so the first
	   moved frame still has it: the picture starts again without. */
	const bool no_gun = freecam_moved && !editing_gun;
	if (no_gun != cl_photo_no_gun)
	{
		cl_photo_no_gun = no_gun;
		vkpt_reset_accumulation();
	}

	if (freecam_zoom != prev_zoom)
	{
		// zoom doesn't reset the player model, but does reset the accumulation
		vkpt_reset_accumulation();
	}
}

bool R_InterceptKey_RTX(unsigned key, bool down)
{
	// keys.c hands Escape over before its menu: 'mat author' leaves on it
	if (key == K_ESCAPE)
		return MAT_AuthorActive() && MAT_AuthorKey(key, down);

	if (cl_paused->integer != 2 || !sv_paused->integer)
		return false;

	/* 'mat author' (mat_author.c): its keys and buttons first - the brush, the
	   panel, undo, F/P locks - before a key bound to pause can end photo mode.
	   What it leaves (WASD/QE, Shift, Ctrl) flies the camera below, and the mouse
	   buttons and wheel are kept from the game as in photo mode. */
	const bool author = MAT_AuthorActive();
	if (author && MAT_AuthorKey(key, down))
		return true;

	const char* kb = Key_GetBindingForKey(key);
	if (kb && strstr(kb, "pause"))
		return false;

	if (!author && cvar_pt_dof->integer != 0 && down && (key == K_MWHEELUP || key == K_MWHEELDOWN))
	{
		cvar_t* var;
		float minvalue;
		float maxvalue;

		if (Key_IsDown(K_SHIFT))
		{
			var = cvar_pt_aperture;
			minvalue = 0.01f;
			maxvalue = 10.f;
		}
		else
		{
			var = cvar_pt_focus;
			minvalue = 1.f;
			maxvalue = 10000.f;
		}

		float factor = Key_IsDown(K_CTRL) ? 1.01f : 1.1f;

		if (key == K_MWHEELDOWN)
			factor = 1.f / factor;

		float value = var->value;
		value *= factor;
		value = max(minvalue, min(maxvalue, value));
		Cvar_SetByVar(var, va("%f", value), FROM_CONSOLE);

		return true;
	}

	switch (key)
	{
	case 'w': freecam_keystate[0] = down; return true;
	case 's': freecam_keystate[1] = down; return true;
	case 'd': freecam_keystate[2] = down; return true;
	case 'a': freecam_keystate[3] = down; return true;
	case 'e': freecam_keystate[4] = down; return true;
	case 'q': freecam_keystate[5] = down; return true;

    // make sure that other keys that control the freecam mode don't
    // interfere with the game, for example MOUSE1 usually maps to fire
    case K_CTRL:
    case K_SHIFT:
    case K_MWHEELDOWN:
    case K_MWHEELUP:
    case K_MOUSE1:
    case K_MOUSE2:
        return true;
	}

	return false;
}
