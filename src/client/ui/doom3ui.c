/*
Copyright (C) 2026

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

/*
==============================================================================

DOOM 3'S OWN MENUS - the page

Single player's "doom 3" (q2rtx.menu: pushmenu doom3; doom3xp for
Resurrection of Evil) opens this page, and the page is Doom 3's own menus:
its main menu with New Game, Load Game and Save Game, and whatever it puts
up after - client/doom3.c (DOOM 3'S OWN MENUS) runs the engine for it, draws
its screen and passes every key and the pointer down. The page closes when
Doom 3's game has the screen again, or Quake II has followed it to its map.

Written for Q2RTX; no Doom 3 code (that stays in the Doom 3 DLLs).

==============================================================================
*/

#include "ui.h"
#include "../client.h"

typedef struct {
    menuFrameWork_t menu;
    const char      *game;      // the engine's: "doom3", "d3xp"
} d3_page_t;

static d3_page_t    m_doom3, m_doom3xp;

static bool D3Page_Push(menuFrameWork_t *self)
{
    return CL_D3_MenuOpen(((d3_page_t *)self)->game);
}

static void D3Page_Pop(menuFrameWork_t *self)
{
    CL_D3_MenuClosed();
}

// no items: the pointer starts in the middle (UI_PushMenu warps it to mins)
static void D3Page_Size(menuFrameWork_t *self)
{
    self->mins[0] = self->maxs[0] = uis.width / 2;
    self->mins[1] = self->maxs[1] = uis.height / 2;
}

static void D3Page_Draw(menuFrameWork_t *self)
{
    // in a window the system's pointer shows; in fullscreen, Doom 3's own
    const bool windowed = !(r_config.flags & QVF_FULLSCREEN);
    if (!CL_D3_MenuDraw(uis.width, uis.height, uis.mouseCoords[0] / (float)uis.width,
                        uis.mouseCoords[1] / (float)uis.height, windowed)) {
        UI_ForceMenuOff();      // Doom 3's game has the screen (UI_Draw allows it)
    }
}

static bool D3Page_Key(menuFrameWork_t *self, int key, bool down)
{
    return CL_D3_MenuKey(key, down);
}

static void D3Page_Char(menuFrameWork_t *self, int ch)
{
    CL_D3_MenuChar(ch);
}

static void D3Page_Init(d3_page_t *p, const char *name, const char *game)
{
    memset(p, 0, sizeof(*p));
    p->game = game;
    p->menu.name = (char *)name;
    p->menu.push = D3Page_Push;
    p->menu.pop = D3Page_Pop;
    p->menu.size = D3Page_Size;
    p->menu.draw = D3Page_Draw;
    p->menu.keyevent = D3Page_Key;
    p->menu.charevent = D3Page_Char;
    // the game Quake II has under it is drawn (its picture of a view for a
    // savegame is taken from that), clear, and covered by the page
    p->menu.transparent = true;
    p->menu.clear_view = true;
    p->menu.own_cursor = true;
    p->menu.color.u32 = MakeColor(0, 0, 0, 255);
    List_Append(&ui_menus, &p->menu.entry);
}

void M_Menu_Doom3(void)
{
    D3Page_Init(&m_doom3, "doom3", "doom3");
    D3Page_Init(&m_doom3xp, "doom3xp", "d3xp");
}
