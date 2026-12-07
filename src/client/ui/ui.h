/*
Copyright (C) 1997-2001 Id Software, Inc.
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

#include "shared/shared.h"
#include "shared/list.h"
#include "common/cmd.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/field.h"
#include "common/zone.h"
#include "client/keys.h"
#include "client/sound/sound.h"
#include "client/client.h"
#include "client/ui.h"
#include "refresh/refresh.h"
#include "../q3player.h"
#include "../q1player.h"

#define UI_Malloc(s)        Z_TagMalloc(s, TAG_UI)
#define UI_Mallocz(s)       Z_TagMallocz(s, TAG_UI)
#define UI_CopyString(s)    Z_TagCopyString(s, TAG_UI)

#define MIN_MENU_ITEMS  64
#define MAX_MENU_ITEMS  250000000

typedef enum {
    MTYPE_BAD,
    MTYPE_SLIDER,
    MTYPE_LIST,
    MTYPE_ACTION,
    MTYPE_SPINCONTROL,
    MTYPE_SEPARATOR,
    MTYPE_FIELD,
    MTYPE_BITFIELD,
    MTYPE_PAIRS,
    MTYPE_STRINGS,
    MTYPE_VALUES,
    MTYPE_TOGGLE,
    MTYPE_STATIC,
    MTYPE_KEYBIND,
    MTYPE_BITMAP,
    MTYPE_SAVEGAME,
    MTYPE_LOADGAME
} menuType_t;

#define QMF_LEFT_JUSTIFY    0x00000001
#define QMF_GRAYED          0x00000002
#define QMF_NUMBERSONLY     0x00000004
#define QMF_HASFOCUS        0x00000008
#define QMF_HIDDEN          0x00000010
#define QMF_DISABLED        0x00000020
#define QMF_CUSTOM_COLOR    0x00000040
// writes its cvar on every change instead of when the menu is left (`--live` in a
// menu script): for settings judged by eye while the menu is open, like HDR's
#define QMF_LIVE            0x00000080
// a map row (`--levelshot` in a menu script): its map's picture,
// levelshots/<map>.jpg, is drawn beside the menu (Menu_DrawLevelshot)
#define QMF_LEVELSHOT       0x00000100

typedef enum {
    QMS_NOTHANDLED,
    QMS_SILENT,
    QMS_IN,
    QMS_MOVE,
    QMS_OUT,
    QMS_BEEP
} menuSound_t;

#define RCOLUMN_OFFSET  (CHAR_WIDTH * 2)
#define LCOLUMN_OFFSET -RCOLUMN_OFFSET

#define GENERIC_SPACING(x)   ((x) + (x) / 4)

#define MENU_SPACING    GENERIC_SPACING(CHAR_HEIGHT)

#define DOUBLE_CLICK_DELAY    300

#define UI_IsItemSelectable(item) \
    ((item)->type != MTYPE_SEPARATOR && \
     (item)->type != MTYPE_STATIC && \
     !((item)->flags & (QMF_GRAYED | QMF_HIDDEN | QMF_DISABLED)))

/* CONDITIONS ON A MENU ITEM - ifeq / ifneq / ifge / ifle in the .menu file.

   TWO THINGS THIS USED TO NOT DO, and both were load-bearing once the video
   menu was split up:

   1. NESTING. There was a single condition slot per menu and Parse_If refused a
      second one, so an item could carry exactly one test. But the whole RTX half
      of the video menu already sits inside `ifeq vid_rtx 1`, which meant nothing
      inside it could be given a condition of its own - there was no way to say
      "DLSS Ray Reconstruction, but only when DLSS is actually on" without
      dropping out of the vid_rtx block and thereby showing the item under
      OpenGL. Conditions now form a STACK and an item stores every condition that
      was open when it was declared, ANDed together.

   2. COMPARISON. Only == and != existed, so an ordered cvar could not express a
      range. cl_fog modes 2 and 3 share most of their settings, and "show this
      for mode 2 AND mode 3" needs >=, not a pair of duplicated menu entries.

   MENU_MAX_CONDITIONS is the nesting depth. The sound menu goes 5 deep (the
   engine, phonon.dll there, spatial simulation, ray traced sound, a GPU that
   can trace it); each level costs a few bytes per item. */
#define MENU_MAX_CONDITIONS 6

typedef enum {
	MENU_COND_EQ,    // ifeq  - show when cvar == value
	MENU_COND_NEQ,   // ifneq - show when cvar != value
	MENU_COND_GE,    // ifge  - show when cvar >= value
	MENU_COND_LE,    // ifle  - show when cvar <= value
	MENU_COND_EQ_OR, // ifeqor - show when cvar == value OR cvar2 == value2
	MENU_COND_NEQ_OR // ifneqor - show when cvar != value OR cvar2 != value2
} menuCondOp_t;

typedef struct menuCondition_s {
	cvar_t *cvar;
	int value;
	menuCondOp_t op;
	cvar_t *cvar2;   // MENU_COND_EQ_OR / NEQ_OR only
	int value2;
} menuCondition_t;

typedef struct menuConditionSet_s {
	menuCondition_t conditions[MENU_MAX_CONDITIONS];
	int count;
} menuConditionSet_t;

typedef struct menuFrameWork_s {
    list_t  entry;

    char    *name, *title, *status;

    void    **items;
    int     nitems;

    bool compact;
    bool transparent;
    bool keywait;
    // `style --clear-view`: the world behind is drawn as it plays, not with the
    // pause menu's blur and HDR dimming - for pages set by eye, like HDR's
    bool clear_view;
    // a Quake III campaign page (q3sp.c): Quake III's cursor, not ours
    bool q3_cursor;
    // a page whose game draws its own pointer (Doom 3's menus, doom3ui.c):
    // ours is not drawn over it in fullscreen
    bool own_cursor;

    qhandle_t image;
    color_t color;
    int y1, y2;

    int mins[2];
    int maxs[2];

    qhandle_t banner;
    vrect_t banner_rc;

    qhandle_t plaque;
    vrect_t plaque_rc;

    qhandle_t logo;
    vrect_t logo_rc;

	qhandle_t footer;
	vrect_t footer_rc;

	menuConditionSet_t current_conditions;

    bool (*push)(struct menuFrameWork_s *);
    void (*pop)(struct menuFrameWork_s *);
    void (*expose)(struct menuFrameWork_s *);
    void (*draw)(struct menuFrameWork_s *);
    void (*size)(struct menuFrameWork_s *);
    void (*free)(struct menuFrameWork_s *);
    menuSound_t (*keydown)(struct menuFrameWork_s *, int);
    // a page that takes every key as it comes, presses and releases, and the
    // characters typed (Doom 3's menus, doom3ui.c): false = not taken, the
    // page is left
    bool (*keyevent)(struct menuFrameWork_s *, int key, bool down);
    void (*charevent)(struct menuFrameWork_s *, int ch);
} menuFrameWork_t;

typedef struct menuCommon_s {
    menuType_t type;
    int id;
    char *name;
    menuFrameWork_t *parent;
    color_t color;
    vrect_t rect;
    char *status;

    int x, y;
    int width, height;

    int flags;
    int uiFlags;

	menuConditionSet_t conditions;

    menuSound_t (*activate)(struct menuCommon_s *);
    menuSound_t (*change)(struct menuCommon_s *);
    menuSound_t (*keydown)(struct menuCommon_s *, int key);
    menuSound_t (*focus)(struct menuCommon_s *, bool gain);
} menuCommon_t;

typedef struct menuField_s {
    menuCommon_t generic;
    inputField_t field;
    cvar_t *cvar;
    int width;
} menuField_t;

#define SLIDER_RANGE 10

typedef struct menuSlider_s {
    menuCommon_t generic;
    cvar_t *cvar;
    bool modified;

    float minvalue;
    float maxvalue;
    float curvalue;
    float step;
    char* format;
    bool percentage;
    char* min_text;     // shown instead of the value at the minimum (`--min-text`), e.g. "auto"
} menuSlider_t;

#define MAX_COLUMNS     8

#define MLIST_SPACING           GENERIC_SPACING(CHAR_HEIGHT)
#define MLIST_BORDER_WIDTH      1
#define MLIST_SCROLLBAR_WIDTH   GENERIC_SPACING(CHAR_WIDTH)
#define MLIST_PRESTEP           3
#define MLIST_PADDING           (MLIST_PRESTEP*2)

#define MLF_HEADER      0x00000001
#define MLF_SCROLLBAR   0x00000002
#define MLF_COLOR       0x00000004

typedef struct menuListColumn_s {
    char *name;
    int width;
    int uiFlags;
} menuListColumn_t;

typedef struct menuList_s {
    menuCommon_t generic;

    void        **items;
    int         numItems;
    int         maxItems;
    int         mlFlags;
    int         extrasize;

    int        prestep;
    int        curvalue;
    int        clickTime;

    char    scratch[8];
    int     scratchCount;
    int     scratchTime;

    int     drag_y;

    menuListColumn_t    columns[MAX_COLUMNS];
    int                 numcolumns;
    int                 sortdir, sortcol;

    menuSound_t (*sort)(struct menuList_s *);
} menuList_t;

typedef struct menuSpinControl_s {
    menuCommon_t generic;
    cvar_t *cvar;

    char    **itemnames;
    char    **itemvalues;
    int     numItems;
    int     curvalue;
    int     pushed;     // curvalue as Menu_Push loaded it; Menu_Pop skips it unmoved

    int         mask;
    bool        negate;

    char        *cmd;   // `pairs --command`: Enter or a click runs it instead of stepping
} menuSpinControl_t;

typedef struct menuAction_s {
    menuCommon_t generic;
    char *cmd;
} menuAction_t;

typedef struct menuSeparator_s {
    menuCommon_t generic;
} menuSeparator_t;

typedef struct menuStatic_s {
    menuCommon_t    generic;
    int             maxChars;
} menuStatic_t;

typedef struct menuBitmap_s {
    menuCommon_t generic;
    qhandle_t pics[2];
    char *cmd;
} menuBitmap_t;

typedef struct menuKeybind_s {
    menuCommon_t    generic;
    char            binding[32];
    char            altbinding[32];
    char            *cmd;
    char            *altstatus;
    bool            pad;        // bind --pad: shows and takes only gamepad buttons
} menuKeybind_t;

#define MAX_PLAYERMODELS 1024

typedef struct playerModelInfo_s {
    int nskins;
    char **skindisplaynames;
    char *directory;
    bool q3;        // a Quake III model: models/players/<directory>/ (q3player.c)
    bool q1;        // Quake's Ranger, from the Quake paks (q1player.c)
    bool ta;        // q3 as well, and Team Arena's (baseq3/missionpack): one of its
                    // characters (shared/ta_characters.h), Fritzkrieg or Pi
} playerModelInfo_t;

/*
THE MODEL GRID. With Quake III models installed there are too many skins to
step through, so Player Setup and the bot picker choose from a page of
thumbnails instead (playerconfig.c): every model and skin, one cell each -
the Quake II ones first, by their 32x32 _i.pcx icons drawn at 64, then the
Quake III ones by their icon_<skin>.tga, then Team Arena's (Matt, 2026-11-26:
"below q3 and call the section Team Arena"). Team uniforms (ctf_r/ctf_b,
red/blue, Team Arena's five teams) and the rerelease's disguise are left out:
the game puts those on by itself.
Without Quake III models (pmGrid false) the old model and skin spin controls
stay.
*/
typedef struct {
    short       model, skin;    // uis.pmi indexes
    qhandle_t   icon;           // 0 = not registered yet, -1 = none
} playerModelCell_t;

void PlayerModel_Load(void);
void PlayerModel_Free(void);
int  PlayerModel_FindCell(const char *value);   // a "model/skin" value's cell
void PlayerModel_CellValue(int cell, char *buf, size_t size);
qhandle_t PlayerModel_CellIcon(int cell);

#define MAX_MENU_DEPTH    8

// animated menu cursor
#define CURSOR_WIDTH    32
#define CURSOR_OFFSET   25

#define NUM_CURSOR_FRAMES 15

typedef struct uiStatic_s {
    bool initialized;
    int realtime;
    int width, height; // scaled
    float scale;
    int menuDepth;
    menuFrameWork_t *layers[MAX_MENU_DEPTH];
    menuFrameWork_t *activeMenu;
    menuCommon_t *mouseTracker;
    int mouseCoords[2];
    bool entersound;        // play after drawing a frame, so caching
                            // won't disrupt the sound
    bool transparent;
    int numPlayerModels;
    playerModelInfo_t pmi[MAX_PLAYERMODELS];
    char weaponModel[32];

    // the model grid (see playerModelCell_t)
    bool pmGrid;                    // Quake III or Quake's models are installed: use it
    int numPmCells;
    int pmQ2First;                  // the first Quake II cell, after Quake's
    int pmQ3First;                  // the first Quake III cell, after Quake II's
    int pmTAFirst;                  // the first Team Arena cell, after Quake III's
    playerModelCell_t *pmCells;
    char **pmCellNames;             // "model / skin", NULL-terminated

    qhandle_t backgroundHandle;
    qhandle_t fontHandle;
    qhandle_t cursorHandle;
    int cursorWidth, cursorHeight;

    qhandle_t bitmapCursors[NUM_CURSOR_FRAMES];

    struct {
        color_t background;
        color_t normal;
        color_t active;
        color_t selection;
        color_t disabled;
    } color;
} uiStatic_t;

extern uiStatic_t   uis;

extern list_t       ui_menus;

extern cvar_t       *ui_debug;

void        UI_PushMenu(menuFrameWork_t *menu);
void        UI_ForceMenuOff(void);
void        UI_PopMenu(void);
void        UI_StartSound(menuSound_t sound);
bool        UI_DoHitTest(void);
bool        UI_CursorInRect(vrect_t *rect);
void        *UI_FormatColumns(int extrasize, ...) q_sentinel;
char        *UI_GetColumn(char *s, int n);
void        UI_DrawString(int x, int y, int flags, const char *string);
void        UI_DrawChar(int x, int y, int flags, int ch);
void        UI_DrawRect8(const vrect_t *rect, int border, int c);
//void        UI_DrawRect32(const vrect_t *rect, int border, uint32_t color);
void        UI_StringDimensions(vrect_t *rc, int flags, const char *string);

void        UI_LoadScript(void);
menuFrameWork_t *UI_FindMenu(const char *name);

// a map's levelshot (levelshots/<map>.jpg), see ui.c
qhandle_t   UI_Levelshot(const char *map, bool unknown);
void        UI_LevelshotForget(void);

void        Menu_Init(menuFrameWork_t *menu);
// re-applies every ifeq/ifneq condition; true if any item changed visibility,
// in which case the caller must re-run the layout
bool        Menu_UpdateConditions(menuFrameWork_t *menu);
void        Menu_Size(menuFrameWork_t *menu);
void        Menu_Draw(menuFrameWork_t *menu);
void        Menu_AddItem(menuFrameWork_t *menu, void *item);
menuSound_t Menu_SelectItem(menuFrameWork_t *menu);
menuSound_t Menu_SlideItem(menuFrameWork_t *menu, int dir);
menuSound_t Menu_KeyEvent(menuCommon_t *item, int key);
menuSound_t Menu_CharEvent(menuCommon_t *item, int key);
menuSound_t Menu_MouseMove(menuCommon_t *item);
menuSound_t Menu_Keydown(menuFrameWork_t *menu, int key);
void        Menu_SetFocus(menuCommon_t *item);
menuSound_t     Menu_AdjustCursor(menuFrameWork_t *menu, int dir);
menuCommon_t    *Menu_ItemAtCursor(menuFrameWork_t *menu);
menuCommon_t    *Menu_HitTest(menuFrameWork_t *menu);
void        MenuList_Init(menuList_t *l);
void        MenuList_SetValue(menuList_t *l, int value);
void        MenuList_Sort(menuList_t *l, int offset,
                          int (*cmpfunc)(const void *, const void *));
void SpinControl_Init(menuSpinControl_t *s);
bool        Menu_Push(menuFrameWork_t *menu);
void        Menu_Pop(menuFrameWork_t *menu);
void        Menu_Free(menuFrameWork_t *menu);

void M_Menu_PlayerConfig(void);
void M_Menu_PlayerModelGrid(void);
void M_Menu_BotPick(void);
void M_Menu_Q3SP(void);         // the Quake III campaign's pages (q3sp.c)
void M_Menu_Doom3(void);        // Doom 3's own menus (doom3ui.c)
// a save menu item's slot, of the game its page shows (menu.c)
const char *UI_SaveSlot(const char *slot);

void UI_SP_Frame(void);
void UI_SP_DrawCursor(void);
void M_Menu_Demos(void);
void M_Menu_Servers(void);

