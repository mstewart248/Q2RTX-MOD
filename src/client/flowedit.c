/*
Copyright (C) 2026 Q2RTX contributors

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

/*
FLOW EDIT - one Flow effect's own settings, on a panel of sliders.

Matt, 2026-12-04, at one of mars_city2's fire jets: "There is so much fire and
smoke here. I liked it everywhere else I saw it. I would like to make this
flame a little smaller without effecting the other flow fire that is
everywhere else ... if I point my cross hair at a flow effect and type "flow
edit" in the console it will take me to UI similar to mat author where I can
adjust the invidual values of the simulation for that instance of the flow
effect ... a bunch of sliders ... So I could turn this one down a little bit
but not effect the other fires I already saw?"

What it edits: the Flow effects a Doom 3 map keeps going - its fire jets
(FIRE JETS), steam vents (VENT STEAM), pipes' steam blasts (STEAM BLASTS) and
lost souls' fire (LOST SOULS' FIRE), client/doom3.c. Each is found again by its
particle system and where its emitter stands, so the settings hold across
saves, reloads and sessions: maps/flow/<map>.cfg, beside the light editor's
maps/lights/<map>.cfg -

    // kind   system   x y z   name value ...
    jet  firejet  -1142.0 -1964.0 212.0   size 0.7 light 3

A setting not in the line is the shared one (its pt_flow_d3_* cvar), so a
jet given only `size` still follows every other cvar. The lost souls fly about
and come and go: theirs is one line for every soul on the map, at no place
("soul lost_flame1  0.0 0.0 0.0  size 0.8"), whichever soul it was set on. Quake II's Flow effects
come and go - explosions, trails - and have nothing to keep settings for.

How: "flow edit" picks the jet, vent or blast nearest the crosshair ("flow
edit list" prints them, "flow edit <n>" picks one by number) and opens the
panel; the game goes on - the gas has to move for a slider to show anything
- and the mouse moves the panel's cursor, not the view: hold the RIGHT button
to look round. Drag a slider, or click its number and type one (Enter); the
wheel over a slider steps it (Shift: ten steps); x puts it back to the shared
setting. Esc, or "close", shuts the panel and writes the file if anything
changed; "save" writes it at once.

What is the effect's own (refresh.h r_flow_tune_t): its size, how much it
gives, how fast, how hot, how it flickers, its light - everything its
emitter puts into Flow. What is not: how the gas behaves once it is out -
rising, cooling, curling, how fast smoke fades, the glow's brightness. Flow
simulates those per LAYER (NvFlowGridSimulateLayerParams), and every fire
jet shares one layer (every vent and blast another), so they stay the
pt_flow_d3_jet_* / pt_flow_d3_steam_* cvars, for all of them at once.
*/

#include "client.h"

static inline float Q_clipf_fe(float a, float lo, float hi)
{
    return a < lo ? lo : a > hi ? hi : a;
}

enum { FE_JET, FE_VENT, FE_BLAST, FE_SOUL, FE_KINDS };
static const char *const fe_kind_name[FE_KINDS] = { "fire jet", "steam vent", "steam blast", "lost soul fire" };
// the file's word for each
static const char *const fe_kind_word[FE_KINDS] = { "jet", "vent", "blast", "soul" };

// shown only with pt_flow_d3_jet_roar 1 (the default) / 0
#define FE_ROAR     1
#define FE_CALM     2

typedef struct {
    int         kind;       // FE_*
    const char  *name;      // in the file, and "flow edit list"
    const char  *label;     // on the panel, at most FE_LABEL characters
    int         tune;       // R_FLOW_TUNE_*
    const char  *cvar;      // the shared setting it stands in for; NULL: a scale, 1 as Doom 3 gives it
    float       lo, hi;     // the slider's range (a typed number may go past it)
    bool        whole;
    int         mode;       // FE_ROAR, FE_CALM, 0 always
    // the map's for EVERY effect of its kind, not this one's own (FE_EVERY):
    // its gas is one layer with theirs
    bool        every;
} fe_param_t;

/* MARCH RESOLUTION (vkpt shader/flow.h FLOW_LAYER_RES_CLASS; Matt, 2026-12-06:
   "make it property there what resolution that effect gets traced at ... maybe
   not every flow effect needs this", "scale the resolution to .25 .50 .75 1").
   The share of the render resolution, each way, the gas is drawn at - in
   quarters. Every fire jet's flame is one Flow layer, and every vent's and
   blast's steam another, and a layer is drawn at one resolution: so it is a
   setting of the MAP's, for every jet (or all the steam) on it, that any one of
   them shows. In the file: "every jet  res 0.5", "every vent  res 0.75".
   So is the size of the CELLS the gas is simulated on (Matt, 12-06, at enpro's
   burning rod: "make the cell size and resolution for the effect options in
   the effect menu"): "every jet  res 0.5  cell 1.25". The lost souls' fire
   has its own layer and grid (vkpt flow.c FLOW_LAYER_D3_SOUL; Matt, 12-07:
   "I should be able to control the cell size and resolution for this effect
   only"): "every soul  res 0.5  cell 1".

   FE_OWN_RES: and a fire jet's OWN march resolution (Matt, 2026-12-15: "how
   come I can't customize the ray march resolution for each jet? I understand
   the cell resolution of the simulation grid likely needs to be shared"),
   "its res" on the panel, "res" in its own line ("jet firejet x y z  res 1").
   The layer is marched at it where the jet's flame is on the screen, and at
   "all jets res" everywhere else (vkpt flow.c MARCH RESOLUTION BY PLACE);
   not set, the jet is the map's like the rest. */
enum { FE_EVERY_JETS, FE_EVERY_STEAM, FE_EVERY_SOULS, FE_EVERY_GROUPS };
static const char *const fe_every_word[FE_EVERY_GROUPS] = { "jet", "vent", "soul" };

static int fe_every_group(int kind)
{
    return kind == FE_JET ? FE_EVERY_JETS : kind == FE_SOUL ? FE_EVERY_SOULS : FE_EVERY_STEAM;
}

// the settings that are the map's for every effect of a kind
/* ...and whether that resolution is halved while the march is slow (DYNAMIC
   MARCH RESOLUTION, vkpt flow.c; Matt, 2026-12-14: "add an option in the flow
   editor for dynamic where when the flow ray march gets above 2ms we half the
   set resolution ... if I had this jet set to 1 it would downscale to .5"):
   "every jet  res 1  dynamic 1". On or off; not set, off. */
enum { FE_EVERY_RES, FE_EVERY_CELL, FE_EVERY_DYNAMIC, FE_EVERY_PARAMS };
static const int fe_every_tune[FE_EVERY_PARAMS] = { R_FLOW_TUNE_RES, R_FLOW_TUNE_CELL, R_FLOW_TUNE_DYNAMIC };
static const char *const fe_every_name[FE_EVERY_PARAMS] = { "res", "cell", "dynamic" };

static int fe_every_param(int tune)
{
    return tune == R_FLOW_TUNE_CELL ? FE_EVERY_CELL : tune == R_FLOW_TUNE_DYNAMIC ? FE_EVERY_DYNAMIC : FE_EVERY_RES;
}

static const fe_param_t fe_params[] = {
    // a fire jet (vkpt flow.c flow_jet_spheres, flow_jet_light)
    { FE_JET, "size",        "size",          R_FLOW_TUNE_SIZE,            NULL,                          0.1f, 3.f },
    { FE_JET, "length",      "length",        R_FLOW_TUNE_LENGTH,          NULL,                          0.1f, 3.f },
    { FE_JET, "width",       "width",         R_FLOW_TUNE_WIDTH,           NULL,                          0.1f, 3.f },
    { FE_JET, "amount",      "amount",        R_FLOW_TUNE_AMOUNT,          NULL,                          0.f,  3.f },
    { FE_JET, "light",       "its light",     R_FLOW_TUNE_JET_LIGHT,       "pt_flow_d3_jet_light",        0.f,  40.f },
    { FE_JET, "exit",        "exit speed",    R_FLOW_TUNE_JET_EXIT,        "pt_flow_d3_jet_exit",         0.f,  8.f,  false, FE_ROAR },
    { FE_JET, "temperature", "heat",          R_FLOW_TUNE_JET_TEMPERATURE, "pt_flow_d3_jet_temperature",  0.f,  5.f },
    { FE_JET, "fuel",        "fuel",          R_FLOW_TUNE_JET_FUEL,        "pt_flow_d3_jet_fuel",         0.f,  3.f },
    { FE_JET, "flame",       "flame core",    R_FLOW_TUNE_JET_FLAME,       "pt_flow_d3_jet_flame",        0.f,  1.f },
    { FE_JET, "root",        "root heat",     R_FLOW_TUNE_JET_ROOT,        "pt_flow_d3_jet_root",         0.f,  3.f,  false, FE_ROAR },
    { FE_JET, "tongues",     "tongues",       R_FLOW_TUNE_JET_TONGUES,     "pt_flow_d3_jet_tongues",      1.f,  16.f, true,  FE_ROAR },
    { FE_JET, "hold",        "hold",          R_FLOW_TUNE_JET_HOLD,        "pt_flow_d3_jet_hold",         0.05f, 1.f },
    { FE_JET, "lumps",       "lumps",         R_FLOW_TUNE_JET_LUMPS,       "pt_flow_d3_jet_lumps",        0.f,  2.f },
    { FE_JET, "slow",        "slow down",     R_FLOW_TUNE_JET_SLOW,        "pt_flow_d3_jet_slow",         0.f,  0.9f, false, FE_ROAR },
    { FE_JET, "sway",        "sway",          R_FLOW_TUNE_JET_SWAY,        "pt_flow_d3_jet_sway",         0.f,  2.f,  false, FE_ROAR },
    { FE_JET, "flicker",     "flicker rate",  R_FLOW_TUNE_JET_FLICKER,     "pt_flow_d3_jet_flicker",      0.f,  20.f, false, FE_ROAR },
    { FE_JET, "surge",       "surge",         R_FLOW_TUNE_JET_SURGE,       "pt_flow_d3_jet_surge",        0.f,  0.9f, false, FE_ROAR },
    { FE_JET, "couple",      "grip / s",      R_FLOW_TUNE_JET_COUPLE,      "pt_flow_d3_jet_couple",       0.f,  100.f },
    { FE_JET, "puffs",       "puffs",         R_FLOW_TUNE_JET_PUFFS,       "pt_flow_d3_jet_puffs",        1.f,  16.f, true,  FE_CALM },
    { FE_JET, "push",        "push speed",    R_FLOW_TUNE_JET_SPEED,       "pt_flow_d3_jet_speed",        0.f,  4.f,  false, FE_CALM },
    { FE_JET, "smoke",       "smoke",         R_FLOW_TUNE_JET_SMOKE,       "pt_flow_d3_jet_smoke",        0.f,  3.f,  false, FE_CALM },
    // its own march resolution where it is on the screen (FE_OWN_RES); not
    // set, "all jets res"
    { FE_JET, "res",         "its res",       R_FLOW_TUNE_OWN_RES,         "pt_flow_d3_jet_res",          0.25f, 1.f },
    { FE_JET, "res",         "all jets res",  R_FLOW_TUNE_RES,             "pt_flow_d3_jet_res",          0.25f, 1.f, false, 0, true },
    { FE_JET, "cell",        "all jets cell", R_FLOW_TUNE_CELL,            "pt_flow_d3_jet_cell_size",    0.5f, 3.f,  false, 0, true },
    { FE_JET, "dynamic",     "all jets dynamic", R_FLOW_TUNE_DYNAMIC,      NULL,                          0.f,  1.f,  true,  0, true },

    // a steam vent (flow_steam_boxes)
    { FE_VENT, "size",        "mouth size",   R_FLOW_TUNE_SIZE,             NULL,                            0.1f, 3.f },
    { FE_VENT, "amount",      "amount",       R_FLOW_TUNE_AMOUNT,           NULL,                            0.f,  3.f },
    { FE_VENT, "speed",       "blow speed",   R_FLOW_TUNE_SPEED,            NULL,                            0.f,  3.f },
    { FE_VENT, "smoke",       "steam",        R_FLOW_TUNE_VENT_SMOKE,       "pt_flow_d3_steam_smoke",        0.f,  5.f },
    { FE_VENT, "expand",      "swell",        R_FLOW_TUNE_VENT_EXPAND,      "pt_flow_d3_steam_expand",       0.f,  6.f },
    { FE_VENT, "strips",      "slots",        R_FLOW_TUNE_VENT_STRIPS,      "pt_flow_d3_steam_strips",       1.f,  16.f, true },
    { FE_VENT, "gap",         "slot gap",     R_FLOW_TUNE_VENT_GAP,         "pt_flow_d3_steam_gap",          0.f,  0.9f },
    { FE_VENT, "gust",        "gusts",        R_FLOW_TUNE_VENT_GUST,        "pt_flow_d3_steam_gust",         0.f,  1.f },
    { FE_VENT, "flutter",     "gust rate",    R_FLOW_TUNE_VENT_FLUTTER,     "pt_flow_d3_steam_flutter",      0.f,  10.f },
    { FE_VENT, "puff",        "puffing",      R_FLOW_TUNE_VENT_PUFF,        "pt_flow_d3_steam_puff",         0.f,  1.f },
    { FE_VENT, "couple",      "grip / s",     R_FLOW_TUNE_VENT_COUPLE,      "pt_flow_d3_steam_couple",       0.f,  120.f },
    { FE_VENT, "wind",        "wind",         R_FLOW_TUNE_VENT_WIND,        "pt_flow_d3_steam_wind",         0.f,  80.f },
    { FE_VENT, "wind_from",   "wind from",    R_FLOW_TUNE_VENT_WIND_FROM,   "pt_flow_d3_steam_wind_from",    0.f,  120.f },
    { FE_VENT, "wind_reach",  "wind reach",   R_FLOW_TUNE_VENT_WIND_REACH,  "pt_flow_d3_steam_wind_reach",   0.f,  160.f },
    { FE_VENT, "wind_couple", "wind grip",    R_FLOW_TUNE_VENT_WIND_COUPLE, "pt_flow_d3_steam_wind_couple",  0.f,  60.f },
    { FE_VENT, "res",         "all steam res", R_FLOW_TUNE_RES,             "pt_flow_d3_steam_res",          0.25f, 1.f, false, 0, true },
    { FE_VENT, "cell",        "all steam cell", R_FLOW_TUNE_CELL,           "pt_flow_d3_steam_cell_size",    0.5f, 3.f,  false, 0, true },
    { FE_VENT, "dynamic",     "all steam dynamic", R_FLOW_TUNE_DYNAMIC,     NULL,                            0.f,  1.f,  true,  0, true },

    // a pipe's steam blast (flow_steam_blast_spheres)
    { FE_BLAST, "size",       "size",         R_FLOW_TUNE_SIZE,             NULL,                                0.1f, 3.f },
    { FE_BLAST, "length",     "length",       R_FLOW_TUNE_LENGTH,           NULL,                                0.1f, 3.f },
    { FE_BLAST, "width",      "width",        R_FLOW_TUNE_WIDTH,            NULL,                                0.1f, 3.f },
    { FE_BLAST, "amount",     "amount",       R_FLOW_TUNE_AMOUNT,           NULL,                                0.f,  3.f },
    { FE_BLAST, "speed",      "speed",        R_FLOW_TUNE_BLAST_SPEED,      "pt_flow_d3_steam_blast_speed",      0.f,  3.f },
    { FE_BLAST, "expansion",  "swell",        R_FLOW_TUNE_BLAST_EXPANSION,  "pt_flow_d3_steam_blast_expansion",  0.f,  120.f },
    { FE_BLAST, "smoke",      "steam",        R_FLOW_TUNE_BLAST_SMOKE,      "pt_flow_d3_steam_blast_smoke",      0.f,  1.f },
    { FE_BLAST, "puffs",      "puffs",        R_FLOW_TUNE_BLAST_PUFFS,      "pt_flow_d3_steam_blast_puffs",      1.f,  16.f, true },
    { FE_BLAST, "hold",       "hold",         R_FLOW_TUNE_BLAST_HOLD,       "pt_flow_d3_steam_blast_hold",       0.05f, 1.f },
    { FE_BLAST, "slow",       "slow down",    R_FLOW_TUNE_BLAST_SLOW,       "pt_flow_d3_steam_blast_slow",       0.f,  0.95f },
    { FE_BLAST, "sway",       "sway",         R_FLOW_TUNE_BLAST_SWAY,       "pt_flow_d3_steam_blast_sway",       0.f,  2.f },
    { FE_BLAST, "flicker",    "flicker rate", R_FLOW_TUNE_BLAST_FLICKER,    "pt_flow_d3_steam_blast_flicker",    0.f,  20.f },
    { FE_BLAST, "couple",     "grip / s",     R_FLOW_TUNE_BLAST_COUPLE,     "pt_flow_d3_steam_blast_couple",     0.f,  120.f },
    { FE_BLAST, "res",        "all steam res", R_FLOW_TUNE_RES,             "pt_flow_d3_steam_res",              0.25f, 1.f, false, 0, true },
    { FE_BLAST, "cell",       "all steam cell", R_FLOW_TUNE_CELL,           "pt_flow_d3_steam_cell_size",        0.5f, 3.f,  false, 0, true },
    { FE_BLAST, "dynamic",    "all steam dynamic", R_FLOW_TUNE_DYNAMIC,     NULL,                                0.f,  1.f,  true,  0, true },

    /* the lost souls' fire - every soul's: a fire jet out of the back of the
       skull (vkpt flow.c LOST SOULS' FIRE, flow_jet_spheres, flow_soul_light),
       the jet's settings and shared cvars, and its own light, flame
       brightness, push up and place. Its light is saved as "glow": a record
       from before 12-07 18:50 had "light" for the old puffs' (36.6 on enpro),
       some 100 times too bright on a jet's fire - left out, with a warning,
       when the map loads. */
    { FE_SOUL, "size",        "size",         R_FLOW_TUNE_SIZE,            NULL,                          0.1f, 3.f },
    { FE_SOUL, "length",      "length",       R_FLOW_TUNE_LENGTH,          NULL,                          0.1f, 3.f },
    { FE_SOUL, "width",       "width",        R_FLOW_TUNE_WIDTH,           NULL,                          0.1f, 3.f },
    { FE_SOUL, "amount",      "amount",       R_FLOW_TUNE_AMOUNT,          NULL,                          0.f,  3.f },
    { FE_SOUL, "glow",        "its light",    R_FLOW_TUNE_SOUL_LIGHT,      "pt_flow_d3_soul_glow",        0.f,  40.f },
    { FE_SOUL, "brightness",  "flame brightness", R_FLOW_TUNE_SOUL_BRIGHTNESS, "pt_flow_d3_soul_brightness", 0.f, 100.f },
    { FE_SOUL, "back",        "out the back", R_FLOW_TUNE_SOUL_BACK,       "d3_soul_fire_back",           0.f,  24.f },
    { FE_SOUL, "rise",        "push up",      R_FLOW_TUNE_SOUL_RISE,       "pt_flow_d3_soul_rise",        0.f,  200.f },
    { FE_SOUL, "exit",        "exit speed",   R_FLOW_TUNE_JET_EXIT,        "pt_flow_d3_jet_exit",         0.f,  8.f },
    { FE_SOUL, "temperature", "heat",         R_FLOW_TUNE_JET_TEMPERATURE, "pt_flow_d3_soul_temperature", 0.f,  5.f },
    { FE_SOUL, "fuel",        "fuel",         R_FLOW_TUNE_JET_FUEL,        "pt_flow_d3_jet_fuel",         0.f,  3.f },
    { FE_SOUL, "flame",       "flame core",   R_FLOW_TUNE_JET_FLAME,       "pt_flow_d3_soul_flame",       0.f,  1.f },
    { FE_SOUL, "root",        "root heat",    R_FLOW_TUNE_JET_ROOT,        "pt_flow_d3_jet_root",         0.f,  3.f },
    { FE_SOUL, "tongues",     "tongues",      R_FLOW_TUNE_JET_TONGUES,     "pt_flow_d3_jet_tongues",      1.f,  16.f, true },
    { FE_SOUL, "hold",        "hold",         R_FLOW_TUNE_JET_HOLD,        "pt_flow_d3_jet_hold",         0.05f, 1.f },
    { FE_SOUL, "lumps",       "lumps",        R_FLOW_TUNE_JET_LUMPS,       "pt_flow_d3_jet_lumps",        0.f,  2.f },
    { FE_SOUL, "slow",        "slow down",    R_FLOW_TUNE_JET_SLOW,        "pt_flow_d3_jet_slow",         0.f,  0.9f },
    { FE_SOUL, "sway",        "sway",         R_FLOW_TUNE_JET_SWAY,        "pt_flow_d3_jet_sway",         0.f,  2.f },
    { FE_SOUL, "flicker",     "flicker rate", R_FLOW_TUNE_JET_FLICKER,     "pt_flow_d3_jet_flicker",      0.f,  20.f },
    { FE_SOUL, "surge",       "surge",        R_FLOW_TUNE_JET_SURGE,       "pt_flow_d3_jet_surge",        0.f,  0.9f },
    { FE_SOUL, "couple",      "grip / s",     R_FLOW_TUNE_JET_COUPLE,      "pt_flow_d3_jet_couple",       0.f,  100.f },
    { FE_SOUL, "res",         "all souls res", R_FLOW_TUNE_RES,            "pt_flow_d3_soul_res",         0.25f, 1.f, false, 0, true },
    { FE_SOUL, "cell",        "all souls cell", R_FLOW_TUNE_CELL,          "pt_flow_d3_soul_cell_size",   0.5f, 3.f,  false, 0, true },
    { FE_SOUL, "dynamic",     "all souls dynamic", R_FLOW_TUNE_DYNAMIC,    NULL,                          0.f,  1.f,  true,  0, true },
};
#define FE_NUM_PARAMS   (int)q_countof(fe_params)

// one effect's own settings, as the file has them
#define FE_MAX_RECORDS  128
typedef struct {
    int             kind;       // FE_*: what its names mean (a jet's and a vent's differ)
    char            system[64];
    vec3_t          at;
    r_flow_tune_t   tune;
} fe_record_t;

#define FE_TARGETS      32
#define FE_ROWS         26      // the most sliders a kind has (a lost soul's: 24)
#define FE_LABEL        17      // "all steam dynamic"

// the panel's controls: a row's slider, number box and x, then the buttons
enum {
    FW_NONE = -1,
    FW_SLIDER0 = 0,
    FW_NUM0 = FW_SLIDER0 + FE_ROWS,
    FW_RESET0 = FW_NUM0 + FE_ROWS,
    FW_SAVE = FW_RESET0 + FE_ROWS,
    FW_RESET_ALL,
    FW_CLOSE,
    FW_PANEL,       // the panel's background: the cursor is on it, nothing else
};

typedef struct {
    int     id;
    float   x, y, w, h;
} fe_widget_t;

static struct {
    // the map the records are of, and its records
    char            map[MAX_QPATH];
    bool            loaded;
    fe_record_t     rec[FE_MAX_RECORDS];
    int             num;
    // the map's MARCH RESOLUTION for every jet, for all the steam: under 0 none
    // (its pt_flow_d3_*_res)
    float           every[FE_EVERY_GROUPS][FE_EVERY_PARAMS];
    bool            dirty;      // changed since the file was last written

    // the panel
    bool            open;
    int             edit;       // the record on it
    int             kind;       // FE_*
    int             rows[FE_ROWS];  // fe_params index of each row shown
    int             num_rows;
    float           cx, cy;     // the cursor, in the panel's pixels
    bool            look;       // the right button held: the mouse looks round
    int             drag;       // the row whose slider the left button holds, -1 none
    int             typing;     // the row whose number is being typed, -1 none
    char            typed[16];
    bool            typed_fresh;    // the next key replaces the whole number
    char            status[96];
    int             status_time;

    fe_widget_t     widgets[3 * FE_ROWS + 8];
    int             num_widgets;
    float           scale;      // virtual pixels per screen pixel, as last drawn
} fe;

static cvar_t *flow_edit_cursor_speed;

/* ------------------------------------------------------------------------- */
/* THE RECORDS AND THE FILE                                                  */
/* ------------------------------------------------------------------------- */

static void fe_status(const char *fmt, ...) q_printf(1, 2);
static void fe_status(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    Q_vsnprintf(fe.status, sizeof(fe.status), fmt, args);
    va_end(args);
    fe.status_time = cls.realtime;
    Com_Printf("flow edit: %s\n", fe.status);
}

static const char *fe_file_name(const char *map)
{
    return va("maps/flow/%s.cfg", map);
}

static int fe_kind_of(const r_flow_emit_t *emit)
{
    if (emit->kind == R_FLOW_JET)
        return FE_JET;
    if (emit->kind == R_FLOW_SOUL)
        return FE_SOUL;
    return emit->blast ? FE_BLAST : FE_VENT;
}

// param `name` of kind `kind`, the map's for every one of the kind (an "every"
// line's) or its own: -1 none. A jet's "res" is both (FE_OWN_RES).
static int fe_param_named(int kind, const char *name, bool every)
{
    for (int i = 0; i < FE_NUM_PARAMS; i++)
        if (fe_params[i].kind == kind && fe_params[i].every == every && !Q_stricmp(fe_params[i].name, name))
            return i;
    return -1;
}

static int fe_find(const char *system, const vec3_t at)
{
    for (int i = 0; i < fe.num; i++)
        if (!Q_stricmp(fe.rec[i].system, system) && DistanceSquared(fe.rec[i].at, at) < 1.0f)
            return i;
    return -1;
}

static void fe_write(void)
{
    if (!fe.map[0])
        return;

    int with = 0;
    for (int i = 0; i < fe.num; i++)
        with += fe.rec[i].tune.set != 0;

    char path[MAX_OSPATH];
    qhandle_t f = FS_EasyOpenFile(path, sizeof(path), FS_MODE_WRITE | FS_FLAG_TEXT, "maps/flow/", fe.map, ".cfg");
    if (!f) {
        fe_status("could not write %s", fe_file_name(fe.map));
        return;
    }
    FS_FPrintf(f, "// Flow effects' own settings for %s - written by \"flow edit\"\n", fe.map);
    FS_FPrintf(f, "// kind (jet, vent, blast, soul)   system   x y z   name value ...   - a soul's: every soul's\n");
    FS_FPrintf(f, "// (a name not given: its shared pt_flow_d3_* cvar)\n");
    FS_FPrintf(f, "// every (jet, vent, soul)   name value ...   - the map's, for every jet / all the steam / every soul\n");
    for (int g = 0; g < FE_EVERY_GROUPS; g++) {
        char line[128] = "";
        for (int e = 0; e < FE_EVERY_PARAMS; e++) {
            if (fe.every[g][e] >= 0.0f)
                Q_strlcat(line, va("  %s %g", fe_every_name[e], fe.every[g][e]), sizeof(line));
        }
        if (line[0])
            FS_FPrintf(f, "every %s%s\n", fe_every_word[g], line);
    }
    for (int i = 0; i < fe.num; i++) {
        const fe_record_t *r = &fe.rec[i];
        if (!r->tune.set)
            continue;
        FS_FPrintf(f, "%s %s  %.1f %.1f %.1f  ", fe_kind_word[r->kind], r->system, r->at[0], r->at[1], r->at[2]);
        for (int p = 0; p < FE_NUM_PARAMS; p++) {
            const fe_param_t *pp = &fe_params[p];
            if (pp->kind == r->kind && (r->tune.set & (1u << pp->tune)))
                FS_FPrintf(f, " %s %g", pp->name, r->tune.value[pp->tune]);
        }
        FS_FPrintf(f, "\n");
    }
    FS_CloseFile(f);
    fe.dirty = false;
    fe_status("wrote %d effect%s to %s", with, with == 1 ? "" : "s", path);
}

static void fe_load(const char *map)
{
    fe.num = 0;
    fe.dirty = false;
    for (int g = 0; g < FE_EVERY_GROUPS; g++)
        for (int e = 0; e < FE_EVERY_PARAMS; e++)
            fe.every[g][e] = -1.0f;
    Q_strlcpy(fe.map, map, sizeof(fe.map));
    fe.loaded = true;

    char *buffer;
    const int len = FS_LoadFile(fe_file_name(map), (void **)&buffer);
    if (len < 0 || !buffer)
        return;

    const char *p = buffer;
    while (*p) {
        // one line, comments off
        char line[MAX_STRING_CHARS];
        size_t n = 0;
        while (*p && *p != '\n' && n < sizeof(line) - 1)
            line[n++] = *p++;
        while (*p && *p != '\n')
            p++;
        if (*p == '\n')
            p++;
        line[n] = 0;
        char *slash = strstr(line, "//");
        if (slash)
            *slash = 0;

        const char *s = line;
        char word[64], system[64];
        Q_strlcpy(word, COM_Parse(&s), sizeof(word));
        if (!word[0])
            continue;
        // the map's, for every effect of a kind (FE_EVERY)
        if (!Q_stricmp(word, "every")) {
            Q_strlcpy(word, COM_Parse(&s), sizeof(word));
            int kind = -1;
            for (int k = 0; k < FE_KINDS; k++)
                if (!Q_stricmp(word, fe_kind_word[k]))
                    kind = k;
            if (kind < 0) {
                Com_WPrintf("%s: \"every %s\": no kind (jet, vent, soul)\n", fe_file_name(map), word);
                continue;
            }
            while (s) {
                char name[64];
                Q_strlcpy(name, COM_Parse(&s), sizeof(name));
                if (!name[0])
                    break;
                const char *v = COM_Parse(&s);
                if (!v[0])
                    break;
                const int q = fe_param_named(kind, name, true);
                if (q < 0) {
                    Com_WPrintf("%s: \"%s\" is no setting for every %s\n", fe_file_name(map), name, fe_kind_name[kind]);
                    continue;
                }
                fe.every[fe_every_group(kind)][fe_every_param(fe_params[q].tune)] = (float)atof(v);
            }
            continue;
        }
        int kind = -1;
        for (int k = 0; k < FE_KINDS; k++)
            if (!Q_stricmp(word, fe_kind_word[k]))
                kind = k;
        if (kind < 0) {
            Com_WPrintf("%s: \"%s\" is no kind (jet, vent, blast, soul)\n", fe_file_name(map), word);
            continue;
        }
        Q_strlcpy(system, COM_Parse(&s), sizeof(system));
        if (!system[0] || !s)
            continue;
        vec3_t at;
        bool ok = true;
        for (int k = 0; k < 3; k++) {
            const char *t = COM_Parse(&s);
            if (!t[0])
                ok = false;
            at[k] = (float)atof(t);
        }
        if (!ok || fe.num >= FE_MAX_RECORDS)
            continue;

        fe_record_t *r = &fe.rec[fe.num];
        memset(r, 0, sizeof(*r));
        r->kind = kind;
        Q_strlcpy(r->system, system, sizeof(r->system));
        VectorCopy(at, r->at);
        while (s) {
            char name[64];
            Q_strlcpy(name, COM_Parse(&s), sizeof(name));
            if (!name[0])
                break;
            const char *v = COM_Parse(&s);
            if (!v[0])
                break;
            const int q = fe_param_named(kind, name, false);
            if (q < 0) {
                Com_WPrintf("%s: \"%s\" is no %s setting of its own\n", fe_file_name(map), name, fe_kind_name[kind]);
                continue;
            }
            r->tune.set |= 1u << fe_params[q].tune;
            r->tune.value[fe_params[q].tune] = (float)atof(v);
        }
        fe.num++;
    }
    FS_FreeFile(buffer);
    if (fe.num)
        Com_DPrintf("flow edit: %d effect%s from %s\n", fe.num, fe.num == 1 ? "" : "s", fe_file_name(map));
}

// the records of the map now loaded
static void fe_sync_map(void)
{
    if (fe.loaded && !strcmp(fe.map, cl.mapname))
        return;
    if (fe.loaded && fe.dirty)
        fe_write();     // the last map's, before it goes
    fe.open = false;
    fe_load(cl.mapname);
}

/* ------------------------------------------------------------------------- */
/* PUTTING THEM IN                                                           */
/* ------------------------------------------------------------------------- */

static float fe_value_of(const fe_record_t *r, int p)
{
    const fe_param_t *pp = &fe_params[p];
    if (r && (r->tune.set & (1u << pp->tune)))
        return r->tune.value[pp->tune];
    // its own resolution not set: the map's for every one of its kind, if set
    if (pp->tune == R_FLOW_TUNE_OWN_RES) {
        const float every = fe.every[fe_every_group(pp->kind)][FE_EVERY_RES];
        if (every >= 0.0f)
            return every;
    }
    if (!pp->cvar)
        return pp->tune == R_FLOW_TUNE_DYNAMIC ? 0.0f : 1.0f;     // a scale; dynamic: off
    const cvar_t *c = Cvar_FindVar(pp->cvar);
    return c ? c->value : 0.0f;
}

// the effect's own settings, if the map's file has any for it
static void fe_apply_own(const char *system, const vec3_t at, r_flow_emit_t *emit)
{
    if (!fe.num)
        return;
    const int i = fe_find(system, at);
    if (i < 0)
        return;
    const fe_record_t *r = &fe.rec[i];
    const int kind = fe_kind_of(emit);
    // made for another kind of effect (d3_steam_blasts changed since): its
    // settings mean other things here
    if (r->kind != kind || !r->tune.set)
        return;

    emit->tune = r->tune;
    const unsigned set = r->tune.set;
    const float size = (set & (1u << R_FLOW_TUNE_SIZE)) ? max(r->tune.value[R_FLOW_TUNE_SIZE], 0.01f) : 1.0f;
    const float length = (set & (1u << R_FLOW_TUNE_LENGTH)) ? max(r->tune.value[R_FLOW_TUNE_LENGTH], 0.01f) : 1.0f;
    const float width = (set & (1u << R_FLOW_TUNE_WIDTH)) ? max(r->tune.value[R_FLOW_TUNE_WIDTH], 0.01f) : 1.0f;
    if (kind == FE_VENT) {
        // a vent's half[0] is its slots' depth, not a length: only its mouth
        emit->half[1] *= size;
        emit->half[2] *= size;
    } else {
        emit->half[0] *= size * length;
        emit->half[1] *= size * width;
        emit->half[2] *= size * width;
    }
    if (set & (1u << R_FLOW_TUNE_AMOUNT))
        emit->thickness *= max(r->tune.value[R_FLOW_TUNE_AMOUNT], 0.0f);
    if (set & (1u << R_FLOW_TUNE_SPEED))
        emit->speed *= max(r->tune.value[R_FLOW_TUNE_SPEED], 0.0f);
}

void CL_FlowEditApply(const char *system, const vec3_t at, r_flow_emit_t *emit)
{
    if (!fe.loaded || strcmp(fe.map, cl.mapname))
        fe_sync_map();
    fe_apply_own(system, at, emit);
    // and the map's for every effect of its kind (FE_EVERY): the renderer's to
    // read, as the cvar it stands in for (vkpt flow.c flow_layer_res_class,
    // flow_layer_cell_size)
    const int g = fe_every_group(fe_kind_of(emit));
    for (int e = 0; e < FE_EVERY_PARAMS; e++) {
        const float v = fe.every[g][e];
        if (v >= 0.0f) {
            emit->tune.set |= 1u << fe_every_tune[e];
            emit->tune.value[fe_every_tune[e]] = v;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* PICKING ONE                                                               */
/* ------------------------------------------------------------------------- */

static cl_flow_target_t fe_targets[FE_TARGETS];

// where along its axis an effect is: a jet's or blast's whole length, a
// vent's mouth and the steam's way out of it
static void fe_target_line(const cl_flow_target_t *t, vec3_t a, vec3_t b, float *radius)
{
    const r_flow_emit_t *e = &t->emit;
    *radius = max(max(e->half[1], e->half[2]), 8.0f) + 8.0f;
    // a lost soul: its skull's middle (`end`) to the end of its jet, out of
    // the back
    if (e->kind == R_FLOW_SOUL) {
        VectorCopy(e->end, a);
        VectorMA(e->origin, e->half[0], e->axis[0], b);
        return;
    }
    const float length = e->blast || e->kind == R_FLOW_JET ? e->half[0] : max(e->half[0], 48.0f);
    VectorCopy(e->origin, a);
    VectorMA(e->origin, length, e->axis[0], b);
}

// how far the view's line passes from segment a-b, and how far along the view
static float fe_ray_to_segment(const vec3_t eye, const vec3_t dir, const vec3_t a, const vec3_t b, float *along)
{
    vec3_t ab, ea;
    VectorSubtract(b, a, ab);
    VectorSubtract(a, eye, ea);
    const float aa = DotProduct(ab, ab), ad = DotProduct(ab, dir);
    float s = 0.0f;     // along the segment, 0 to 1
    // the segment's point nearest the line, by a few steps of the closed form
    if (aa > 1e-6f) {
        const float denom = aa - ad * ad;
        if (denom > 1e-6f)
            s = (ad * DotProduct(ea, dir) - DotProduct(ea, ab)) / denom;
        s = Q_clipf_fe(s, 0.0f, 1.0f);
    }
    vec3_t p, ep;
    VectorMA(a, s, ab, p);
    VectorSubtract(p, eye, ep);
    *along = DotProduct(ep, dir);
    vec3_t off;
    VectorMA(ep, -*along, dir, off);
    return VectorLength(off);
}

static int fe_pick(int num)
{
    int best = -1;
    float best_score = 0.0f;
    for (int i = 0; i < num; i++) {
        vec3_t a, b;
        float radius, along;
        fe_target_line(&fe_targets[i], a, b, &radius);
        const float d = fe_ray_to_segment(cl.refdef.vieworg, cl.v_forward, a, b, &along);
        if (along < 0.0f)
            continue;
        // close to its line for its size, and the nearer the better: an
        // angle, so a far one is not passed over for being small
        const float score = atan2f(max(d - radius, 0.0f), max(along, 1.0f)) + 0.001f * along / 1000.0f;
        if (best < 0 || score < best_score) {
            best = i;
            best_score = score;
        }
    }
    // within about 30 degrees of the crosshair. It was 12 (Matt, 2026-12-06, enpro:
    // "the flow editor UI isn't coming up" - the console said nothing at the
    // crosshair, with one jet 276 units off): the line measured to is the
    // emitter's own, and the flame seen rises and drifts well off it. The best
    // one wins anyway, so a wide cone costs nothing.
    return best_score < 0.52f ? best : -1;
}

/* ------------------------------------------------------------------------- */
/* THE PANEL                                                                 */
/* ------------------------------------------------------------------------- */

static void fe_rows_for(int kind)
{
    const cvar_t *roar = Cvar_FindVar("pt_flow_d3_jet_roar");
    const int mode = roar && !roar->integer ? FE_CALM : FE_ROAR;
    fe.num_rows = 0;
    for (int p = 0; p < FE_NUM_PARAMS && fe.num_rows < FE_ROWS; p++) {
        if (fe_params[p].kind != kind)
            continue;
        if (fe_params[p].mode && fe_params[p].mode != mode)
            continue;
        fe.rows[fe.num_rows++] = p;
    }
}

// a virtual screen about 720 lines tall, as mat author's
static float fe_ui_scale(void)
{
    return 1.0f / (float)max(1, (int)((float)r_config.height / 720.0f + 0.5f));
}

static void fe_open(int target)
{
    const cl_flow_target_t *t = &fe_targets[target];
    const int kind = fe_kind_of(&t->emit);
    int i = fe_find(t->system, t->at);
    if (i < 0) {
        if (fe.num >= FE_MAX_RECORDS) {
            fe_status("too many edited effects on this map (%d)", FE_MAX_RECORDS);
            return;
        }
        i = fe.num++;
        memset(&fe.rec[i], 0, sizeof(fe.rec[i]));
        fe.rec[i].kind = kind;
        Q_strlcpy(fe.rec[i].system, t->system, sizeof(fe.rec[i].system));
        VectorCopy(t->at, fe.rec[i].at);
    }
    if (fe.rec[i].kind != kind) {
        // the file's was for another kind of effect: started again as this one
        fe.rec[i].kind = kind;
        fe.rec[i].tune.set = 0;
    }
    fe.edit = i;
    fe.kind = kind;
    fe_rows_for(kind);
    fe.open = true;
    fe.drag = fe.typing = -1;
    fe.look = false;
    fe.cx = fe.cy = -1.0f;     // put by the first draw
    fe.scale = fe_ui_scale();
    Con_Close(true);
    if (kind == FE_SOUL)
        fe_status("%s - every lost soul on this map%s", fe_kind_name[kind],
                  t->drawn ? "" : " - Flow does not have this one now (d3_soul_fire 0, or its pool full?)");
    else
        fe_status("%s %s at (%.0f %.0f %.0f)%s", fe_kind_name[kind], t->system, t->at[0], t->at[1], t->at[2],
                  t->drawn ? "" : " - Flow does not have it now (too far, or d3_steam / d3_fire 0?)");
}

static void fe_close(void)
{
    if (!fe.open)
        return;
    fe.open = false;
    fe.drag = fe.typing = -1;
    fe.look = false;
    if (fe.dirty)
        fe_write();
}

bool CL_FlowEditOpen(void)
{
    return fe.open;
}

// a row of the map's for every effect of its kind (FE_EVERY): its value, under 0 none
static float *fe_every_slot(int row)
{
    const fe_param_t *p = &fe_params[fe.rows[row]];
    return p->every ? &fe.every[fe_every_group(fe.kind)][fe_every_param(p->tune)] : NULL;
}

static void fe_set(int row, float v)
{
    if (row < 0 || row >= fe.num_rows || fe.edit < 0)
        return;
    const fe_param_t *p = &fe_params[fe.rows[row]];
    if (p->whole)
        v = floorf(v + 0.5f);
    float *every = fe_every_slot(row);
    if (every) {
        const char *who = fe.kind == FE_JET ? "fire jet" : fe.kind == FE_SOUL ? "lost soul" : "steam vent and blast";
        const bool cell = p->tune == R_FLOW_TUNE_CELL;
        if (p->tune == R_FLOW_TUNE_DYNAMIC) {
            v = v >= 0.5f ? 1.0f : 0.0f;
            if (*every != v) {
                *every = v;
                fe.dirty = true;
                if (v > 0.0f)
                    fe_status("every %s on this map: half its resolution while the flow march is over %g ms",
                              who, Cvar_VariableValue("pt_flow_res_dynamic_ms"));
                else
                    fe_status("every %s on this map: its resolution, never halved", who);
            }
            return;
        }
        if (cell)       // the cell size, in twentieths of a unit, 0.5 to 4
            v = Q_clipf_fe(floorf(v * 20.0f + 0.5f) / 20.0f, 0.5f, 4.0f);
        else            // MARCH RESOLUTION: in quarters, 0.25 to 1
            v = Q_clipf_fe(floorf(v * 4.0f + 0.5f) * 0.25f, 0.25f, 1.0f);
        if (*every != v) {
            *every = v;
            fe.dirty = true;
            if (cell)
                fe_status("every %s on this map: simulated on cells of %g units", who, v);
            else
                fe_status("every %s on this map: drawn at %g of the resolution", who, v);
        }
        return;
    }
    fe_record_t *r = &fe.rec[fe.edit];
    // its own MARCH RESOLUTION (FE_OWN_RES): in quarters, 0.25 to 1, as the map's
    const bool own_res = p->tune == R_FLOW_TUNE_OWN_RES;
    if (own_res)
        v = Q_clipf_fe(floorf(v * 4.0f + 0.5f) * 0.25f, 0.25f, 1.0f);
    if ((r->tune.set & (1u << p->tune)) && r->tune.value[p->tune] == v)
        return;
    r->tune.set |= 1u << p->tune;
    r->tune.value[p->tune] = v;
    fe.dirty = true;
    if (own_res)
        fe_status("this %s: drawn at %g of the resolution where it is on the screen", fe_kind_name[fe.kind], v);
}

static void fe_reset(int row)
{
    if (row < 0 || row >= fe.num_rows || fe.edit < 0)
        return;
    float *every = fe_every_slot(row);
    if (every) {
        if (*every >= 0.0f) {
            *every = -1.0f;
            fe.dirty = true;
        }
        return;
    }
    fe_record_t *r = &fe.rec[fe.edit];
    const unsigned bit = 1u << fe_params[fe.rows[row]].tune;
    if (r->tune.set & bit) {
        r->tune.set &= ~bit;
        fe.dirty = true;
    }
}

static float fe_row_value(int row)
{
    const float *every = fe_every_slot(row);
    if (every && *every >= 0.0f)
        return *every;
    return fe_value_of(fe.edit >= 0 ? &fe.rec[fe.edit] : NULL, fe.rows[row]);
}

static bool fe_row_set(int row)
{
    const float *every = fe_every_slot(row);
    if (every)
        return *every >= 0.0f;
    return fe.edit >= 0 && (fe.rec[fe.edit].tune.set & (1u << fe_params[fe.rows[row]].tune));
}

static const char *fe_number(float v, bool whole)
{
    if (whole)
        return va("%d", (int)floorf(v + 0.5f));
    const float a = fabsf(v);
    if (a >= 100.0f)
        return va("%.0f", v);
    if (a >= 10.0f)
        return va("%.1f", v);
    if (a >= 1.0f)
        return va("%.2f", v);
    return va("%.3f", v);
}

// the panel's controls, as last drawn
static void fe_widget(int id, float x, float y, float w, float h)
{
    if (fe.num_widgets >= (int)q_countof(fe.widgets))
        return;
    fe_widget_t *wd = &fe.widgets[fe.num_widgets++];
    wd->id = id;
    wd->x = x;
    wd->y = y;
    wd->w = w;
    wd->h = h;
}

static const fe_widget_t *fe_widget_find(int id)
{
    for (int i = 0; i < fe.num_widgets; i++)
        if (fe.widgets[i].id == id)
            return &fe.widgets[i];
    return NULL;
}

static int fe_widget_at(float x, float y)
{
    // the controls before the panel under them
    int hit = FW_NONE;
    for (int i = 0; i < fe.num_widgets; i++) {
        const fe_widget_t *w = &fe.widgets[i];
        if (x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h) {
            if (w->id != FW_PANEL)
                return w->id;
            hit = FW_PANEL;
        }
    }
    return hit;
}

// the left button holding row `row`'s slider at the cursor
static void fe_drag_to_cursor(int row)
{
    const fe_widget_t *w = fe_widget_find(FW_SLIDER0 + row);
    if (!w)
        return;
    const fe_param_t *p = &fe_params[fe.rows[row]];
    const float t = Q_clipf_fe((fe.cx - (w->x + 3.0f)) / max(w->w - 6.0f, 1.0f), 0.0f, 1.0f);
    fe_set(row, p->lo + (p->hi - p->lo) * t);
}

/* What fe_set snaps a row of the map's (FE_EVERY) to: a quarter of the
   resolution, a twentieth of a unit of cell; 0 for any other row. A wheel
   step must be at least this. A hundredth of the slider, as the other rows
   step, was 0.0075 of resolution, which fe_set snapped straight back: the
   jets' res sat at 0.5 whatever the wheel did (Matt, 2026-12-14: "they are
   locked at .5. The slider doesn't move"). */
static float fe_snap_unit(const fe_param_t *p)
{
    if (p->tune == R_FLOW_TUNE_OWN_RES)
        return 0.25f;   // a jet's own resolution (FE_OWN_RES), as the map's
    if (!p->every)
        return 0.0f;
    return p->tune == R_FLOW_TUNE_CELL ? 0.05f : p->tune == R_FLOW_TUNE_DYNAMIC ? 1.0f : 0.25f;
}

static void fe_step(int row, int steps)
{
    const fe_param_t *p = &fe_params[fe.rows[row]];
    float step = p->whole ? 1.0f : (p->hi - p->lo) * 0.01f;
    const float unit = fe_snap_unit(p);
    if (unit > 0.0f) {
        step = unit;
        // the res: one place a wheel step, Shift or not - it has only four
        if ((p->tune == R_FLOW_TUNE_RES || p->tune == R_FLOW_TUNE_OWN_RES || p->tune == R_FLOW_TUNE_DYNAMIC) &&
            (steps > 1 || steps < -1))
            steps = steps > 0 ? 1 : -1;
    }
    fe_set(row, fe_row_value(row) + steps * step);
}

static void fe_typing_done(bool keep)
{
    if (fe.typing >= 0 && keep && fe.typed[0]) {
        char *end;
        const float v = strtof(fe.typed, &end);
        if (end != fe.typed)
            fe_set(fe.typing, v);
    }
    fe.typing = -1;
}

static void fe_press(int id)
{
    if (fe.typing >= 0 && id != FW_NUM0 + fe.typing)
        fe_typing_done(true);

    if (id >= FW_SLIDER0 && id < FW_SLIDER0 + fe.num_rows) {
        fe.drag = id - FW_SLIDER0;
        fe_drag_to_cursor(fe.drag);
    } else if (id >= FW_NUM0 && id < FW_NUM0 + fe.num_rows) {
        fe.typing = id - FW_NUM0;
        Q_strlcpy(fe.typed, fe_number(fe_row_value(fe.typing), fe_params[fe.rows[fe.typing]].whole), sizeof(fe.typed));
        fe.typed_fresh = true;
    } else if (id >= FW_RESET0 && id < FW_RESET0 + fe.num_rows) {
        fe_reset(id - FW_RESET0);
    } else if (id == FW_SAVE) {
        fe_write();
    } else if (id == FW_RESET_ALL) {
        if (fe.edit >= 0 && fe.rec[fe.edit].tune.set) {
            fe.rec[fe.edit].tune.set = 0;
            fe.dirty = true;
            fe_status("all back to the shared settings");
        }
    } else if (id == FW_CLOSE) {
        fe_close();
    }
}

/* ------------------------------------------------------------------------- */
/* INPUT                                                                     */
/* ------------------------------------------------------------------------- */

bool CL_FlowEditMouse(int dx, int dy)
{
    if (!fe.open)
        return false;
    // the right button held: the game's, to look round
    if (fe.look)
        return false;
    const float speed = (float)r_config.height / 1080.0f * fe.scale
        * (flow_edit_cursor_speed ? Cvar_ClampValue(flow_edit_cursor_speed, 0.1f, 10.0f) : 1.0f);
    // a slider held: slower, so it moves a step at a time; Shift slower still
    // - but not the resolution's, which has only four places to be
    float slow = 1.0f;
    if (fe.drag >= 0) {
        const fe_param_t *p = &fe_params[fe.rows[fe.drag]];
        if (!((p->every && p->tune == R_FLOW_TUNE_RES) || p->tune == R_FLOW_TUNE_OWN_RES))
            slow = Key_IsDown(K_SHIFT) ? 0.0625f : 0.25f;
    }
    const float w = (float)r_config.width * fe.scale, h = (float)r_config.height * fe.scale;
    fe.cx = Q_clipf_fe(fe.cx + dx * speed * slow, 0.0f, w - 1.0f);
    fe.cy = Q_clipf_fe(fe.cy + dy * speed * slow, 0.0f, h - 1.0f);
    if (fe.drag >= 0)
        fe_drag_to_cursor(fe.drag);
    return true;
}

bool CL_FlowEditKey(unsigned key, bool down)
{
    if (!fe.open)
        return false;

    // a new map, or the game gone: shut
    if (cls.state != ca_active || strcmp(fe.map, cl.mapname)) {
        fe_close();
        return false;
    }

    if (key == K_ESCAPE) {
        if (down) {
            if (fe.typing >= 0)
                fe_typing_done(false);
            else
                fe_close();
        }
        return true;
    }

    if (key == K_MOUSE2) {
        fe.look = down;
        if (down) {
            fe.drag = -1;
            fe_typing_done(true);
        }
        return true;
    }

    if (key == K_MOUSE1) {
        if (down) {
            const int id = fe_widget_at(fe.cx, fe.cy);
            if (id != FW_NONE && id != FW_PANEL)
                fe_press(id);
            else if (fe.typing >= 0)
                fe_typing_done(true);
        } else if (!down) {
            fe.drag = -1;
        }
        return true;
    }

    if (key == K_MWHEELUP || key == K_MWHEELDOWN) {
        if (down) {
            const int id = fe_widget_at(fe.cx, fe.cy);
            int row = -1;
            if (id >= FW_SLIDER0 && id < FW_SLIDER0 + fe.num_rows)
                row = id - FW_SLIDER0;
            else if (id >= FW_NUM0 && id < FW_NUM0 + fe.num_rows)
                row = id - FW_NUM0;
            if (row >= 0) {
                fe_typing_done(true);
                fe_step(row, (key == K_MWHEELUP ? 1 : -1) * (Key_IsDown(K_SHIFT) ? 10 : 1));
            }
        }
        // never a weapon change while the panel is up
        return true;
    }

    // a number being typed: its keys, and nothing of them to the game
    if (fe.typing >= 0) {
        if (!down)
            return (key < 128 && Q_isprint(key)) || key == K_BACKSPACE || key == K_ENTER || key == K_KP_ENTER;
        if (key == K_ENTER || key == K_KP_ENTER) {
            fe_typing_done(true);
            return true;
        }
        if (key == K_BACKSPACE) {
            if (fe.typed_fresh)
                fe.typed[0] = 0;
            else if (fe.typed[0])
                fe.typed[strlen(fe.typed) - 1] = 0;
            fe.typed_fresh = false;
            return true;
        }
        if ((key >= '0' && key <= '9') || key == '.' || key == '-') {
            if (fe.typed_fresh)
                fe.typed[0] = 0;
            fe.typed_fresh = false;
            const size_t n = strlen(fe.typed);
            if (n < sizeof(fe.typed) - 1) {
                fe.typed[n] = (char)key;
                fe.typed[n + 1] = 0;
            }
            return true;
        }
        // any other printable key is swallowed too: no walking off mid-number
        return key < 128 && Q_isprint(key);
    }

    // the rest - walking, the console, screenshots - as ever
    return false;
}

/* ------------------------------------------------------------------------- */
/* DRAWING                                                                   */
/* ------------------------------------------------------------------------- */

#define FE_LINE         12.0f
#define FE_NUMBOX_W     (6 * CHAR_WIDTH + 4)

static qhandle_t fe_font;

static void fe_fill(float x, float y, float w, float h, uint32_t color)
{
    R_DrawFill32((int)x, (int)y, (int)w, (int)h, color);
}

static void fe_text(float x, float y, int flags, const char *s, int max_chars)
{
    if (max_chars > 0)
        R_DrawString((int)x, (int)y, flags, (size_t)max_chars, s, fe_font);
}

static void fe_button(int id, float x, float y, float w, const char *label, bool lit)
{
    const bool over = fe_widget_at(fe.cx, fe.cy) == id;
    fe_fill(x, y, w, 11, lit ? MakeColor(190, 110, 30, 240) : over ? MakeColor(90, 90, 90, 240) : MakeColor(60, 60, 60, 240));
    const int n = (int)strlen(label);
    fe_text(x + (w - n * CHAR_WIDTH) * 0.5f, y + 2, 0, label, n);
    fe_widget(id, x, y, w, 11);
}

// where a point in the world is on the screen, in the panel's pixels; false behind
static bool fe_to_screen(const vec3_t p, float *x, float *y)
{
    vec3_t d;
    VectorSubtract(p, cl.refdef.vieworg, d);
    const float z = DotProduct(d, cl.v_forward);
    if (z < 1.0f)
        return false;
    const float tx = tanf(DEG2RAD(cl.refdef.fov_x) * 0.5f), ty = tanf(DEG2RAD(cl.refdef.fov_y) * 0.5f);
    if (tx <= 0.0f || ty <= 0.0f)
        return false;
    const float w = (float)r_config.width * fe.scale, h = (float)r_config.height * fe.scale;
    *x = w * 0.5f * (1.0f + DotProduct(d, cl.v_right) / (z * tx));
    *y = h * 0.5f * (1.0f - DotProduct(d, cl.v_up) / (z * ty));
    return true;
}

// a corner bracket round a point on the screen: what is being edited
static void fe_mark(const vec3_t p, const char *label)
{
    float x, y;
    if (!fe_to_screen(p, &x, &y))
        return;
    const uint32_t c = MakeColor(255, 170, 60, 255);
    const float r = 10.0f;
    fe_fill(x - r, y - r, 5, 1, c);
    fe_fill(x - r, y - r, 1, 5, c);
    fe_fill(x + r - 4, y - r, 5, 1, c);
    fe_fill(x + r, y - r, 1, 5, c);
    fe_fill(x - r, y + r, 5, 1, c);
    fe_fill(x - r, y + r - 4, 1, 5, c);
    fe_fill(x + r - 4, y + r, 5, 1, c);
    fe_fill(x + r, y + r - 4, 1, 5, c);
    fe_text(x + r + 3, y - 4, UI_ALTCOLOR, label, 24);
}

void CL_FlowEditDraw(void)
{
    if (!fe.open)
        return;
    if (cls.state != ca_active || strcmp(fe.map, cl.mapname)) {
        fe_close();
        return;
    }

    fe.scale = fe_ui_scale();
    fe_font = R_RegisterFont("conchars");
    R_SetScale(fe.scale);
    R_SetAlphaScale(1.0f);
    R_ClearColor();

    const float sw = (float)r_config.width * fe.scale, sh = (float)r_config.height * fe.scale;
    fe.num_widgets = 0;

    // the effect: where it is now, if Flow still has it
    const int num = CL_D3_FlowTargets(fe_targets, FE_TARGETS);
    const fe_record_t *r = &fe.rec[fe.edit];
    const cl_flow_target_t *t = NULL;
    for (int i = 0; i < num; i++)
        if (!Q_stricmp(fe_targets[i].system, r->system) && DistanceSquared(fe_targets[i].at, r->at) < 1.0f)
            t = &fe_targets[i];
    if (t)
        fe_mark(t->emit.origin, t->system);

    // the panel, at the right
    const float pw = 2 * 8 + FE_LABEL * CHAR_WIDTH + 8 + 150 + 8 + FE_NUMBOX_W + 4 + 11;
    const float px = sw - pw - 10.0f, py = 40.0f;
    const float ph = 8 + 3 * FE_LINE + 4 + fe.num_rows * (FE_LINE + 2) + 8 + 11 + 8 + 3 * FE_LINE + 8;
    if (fe.cx < 0.0f) {
        fe.cx = px + pw * 0.5f;
        fe.cy = py + ph * 0.5f;
    }
    fe_widget(FW_PANEL, px, py, pw, ph);
    fe_fill(px, py, pw, ph, MakeColor(0, 0, 0, 190));
    fe_fill(px, py, pw, 1, MakeColor(190, 110, 30, 255));

    float x = px + 8, y = py + 8;
    fe_text(x, y, UI_ALTCOLOR, va("FLOW EDIT - %s", fe_kind_name[fe.kind]), 40);
    y += FE_LINE;
    fe_text(x, y, 0, va("%s at %.0f %.0f %.0f", r->system, r->at[0], r->at[1], r->at[2]), 40);
    y += FE_LINE;
    fe_text(x, y, 0, t && t->drawn ? "orange = its own, white = shared" : "NOT IN FLOW NOW (too far?)", 40);
    y += FE_LINE + 4;

    const float slider_x = x + FE_LABEL * CHAR_WIDTH + 8, slider_w = 150.0f;
    const float num_x = slider_x + slider_w + 8, reset_x = num_x + FE_NUMBOX_W + 4;
    for (int row = 0; row < fe.num_rows; row++) {
        const fe_param_t *p = &fe_params[fe.rows[row]];
        const bool own = fe_row_set(row);
        const float v = fe_row_value(row);

        fe_text(x, y + 2, own ? UI_ALTCOLOR : 0, p->label, FE_LABEL);

        // the slider
        const float tt = Q_clipf_fe((v - p->lo) / max(p->hi - p->lo, 1e-6f), 0.0f, 1.0f);
        fe_fill(slider_x, y + 5, slider_w, 3, MakeColor(40, 40, 40, 255));
        fe_fill(slider_x, y + 5, slider_w * tt, 3, own ? MakeColor(190, 110, 30, 255) : MakeColor(120, 120, 120, 255));
        fe_fill((float)((int)(slider_x + slider_w * tt) - 1), y + 1, 3, 11,
                fe.drag == row ? MakeColor(255, 200, 120, 255) : MakeColor(255, 255, 255, 255));
        fe_widget(FW_SLIDER0 + row, slider_x - 3, y, slider_w + 6, 13);

        // its number
        const bool typing = fe.typing == row;
        char text[24];
        if (typing)
            Q_snprintf(text, sizeof(text), "%s_", fe.typed);
        else if (p->tune == R_FLOW_TUNE_DYNAMIC)
            Q_strlcpy(text, v >= 0.5f ? "on" : "off", sizeof(text));
        else
            Q_strlcpy(text, fe_number(v, p->whole), sizeof(text));
        const uint32_t edge = typing ? MakeColor(255, 170, 60, 255) : MakeColor(110, 110, 110, 255);
        fe_fill(num_x, y + 1, FE_NUMBOX_W, 11, typing && fe.typed_fresh ? MakeColor(120, 70, 20, 255) : MakeColor(16, 16, 16, 255));
        fe_fill(num_x, y + 1, FE_NUMBOX_W, 1, edge);
        fe_fill(num_x, y + 11, FE_NUMBOX_W, 1, edge);
        fe_fill(num_x, y + 1, 1, 11, edge);
        fe_fill(num_x + FE_NUMBOX_W - 1, y + 1, 1, 11, edge);
        const int n = min((int)strlen(text), 6);
        fe_text(num_x + FE_NUMBOX_W - 2 - n * CHAR_WIDTH, y + 3, own ? UI_ALTCOLOR : 0, text + strlen(text) - n, n);
        fe_widget(FW_NUM0 + row, num_x, y + 1, FE_NUMBOX_W, 11);

        // back to the shared one
        if (own) {
            fe_fill(reset_x, y + 1, 11, 11, fe_widget_at(fe.cx, fe.cy) == FW_RESET0 + row ? MakeColor(150, 60, 40, 255) : MakeColor(70, 40, 30, 255));
            fe_text(reset_x + 2, y + 3, 0, "x", 1);
            fe_widget(FW_RESET0 + row, reset_x, y + 1, 11, 11);
        }
        y += FE_LINE + 2;
    }

    y += 8;
    const float bw = (pw - 16 - 2 * 6) / 3.0f;
    fe_button(FW_SAVE, x, y, bw, fe.dirty ? "save *" : "save", false);
    fe_button(FW_RESET_ALL, x + bw + 6, y, bw, "all shared", false);
    fe_button(FW_CLOSE, x + 2 * (bw + 6), y, bw, "close", false);
    y += 11 + 8;

    fe_text(x, y, 0, "right button: look  wheel: step (Shift x10)", 48);
    y += FE_LINE;
    fe_text(x, y, 0, "click a number to type it, Enter; Esc: close", 48);
    y += FE_LINE;
    if (fe.status[0] && cls.realtime - fe.status_time < 6000)
        fe_text(x, y, UI_ALTCOLOR, fe.status, 48);

    // the cursor, unless the mouse is looking
    if (!fe.look) {
        const uint32_t black = MakeColor(0, 0, 0, 255), white = MakeColor(255, 255, 255, 255);
        fe_fill(fe.cx - 5, fe.cy - 1, 11, 3, black);
        fe_fill(fe.cx - 1, fe.cy - 5, 3, 11, black);
        fe_fill(fe.cx - 4, fe.cy, 9, 1, white);
        fe_fill(fe.cx, fe.cy - 4, 1, 9, white);
    }

    (void)sh;
    R_SetScale(1.0f);
}

/* ------------------------------------------------------------------------- */
/* THE COMMAND                                                               */
/* ------------------------------------------------------------------------- */

static void fe_list(int num)
{
    if (!num) {
        Com_Printf("No fire jets, steam vents, steam blasts or lost souls near enough for Flow here.\n");
        return;
    }
    for (int i = 0; i < num; i++) {
        const cl_flow_target_t *t = &fe_targets[i];
        vec3_t d;
        VectorSubtract(t->emit.origin, cl.refdef.vieworg, d);
        const int r = fe_find(t->system, t->at);
        const bool own = r >= 0 && fe.rec[r].tune.set;
        // a lost soul's record is every soul's, at no place: where this one is
        const float *at = fe_kind_of(&t->emit) == FE_SOUL ? t->emit.origin : t->at;
        Com_Printf("%2d  %-11s %-22s at %6.0f %6.0f %6.0f  %5.0f units%s%s\n", i,
                   fe_kind_name[fe_kind_of(&t->emit)], t->system, at[0], at[1], at[2],
                   VectorLength(d), t->drawn ? "" : "  (not in Flow now)", own ? "  - its own settings" : "");
    }
}

static void CL_Flow_f(void)
{
    const char *sub = Cmd_Argv(1);
    // "flow list", "flow 0", "flow save", "flow off": "edit" left out
    const bool bare = !Q_stricmp(sub, "list") || !Q_stricmp(sub, "save") || !Q_stricmp(sub, "off")
        || !Q_stricmp(sub, "close") || Q_isdigit(sub[0]);
    if (!bare && Q_stricmp(sub, "edit")) {
        Com_Printf("usage: flow edit [list | <n> | save | off]\n"
                   "  flow edit         the fire jet, steam vent or steam blast at the crosshair, on a panel\n"
                   "  flow edit list    the ones Flow can have here, numbered; flow edit <n> picks one\n"
                   "  flow edit save    writes maps/flow/<map>.cfg now (closing the panel does too)\n");
        return;
    }
    if (cls.state != ca_active) {
        Com_Printf("flow edit: not in a game\n");
        return;
    }
    if (!CL_D3_Active()) {
        Com_Printf("flow edit: Doom 3 maps' fire jets, steam vents and steam blasts only - Quake II's Flow effects come and go\n");
        return;
    }
    fe_sync_map();

    const char *arg = bare ? sub : Cmd_Argv(2);
    if (!Q_stricmp(arg, "off") || !Q_stricmp(arg, "close")) {
        fe_close();
        return;
    }
    if (!Q_stricmp(arg, "save")) {
        fe_write();
        return;
    }

    const int num = CL_D3_FlowTargets(fe_targets, FE_TARGETS);
    if (!Q_stricmp(arg, "list")) {
        fe_list(num);
        return;
    }

    int target;
    if (arg[0]) {
        target = Q_isdigit(arg[0]) ? atoi(arg) : -1;
        if (target < 0 || target >= num) {
            Com_Printf("flow edit: no %s - \"flow edit list\"\n", arg);
            return;
        }
    } else {
        target = fe_pick(num);
        if (target < 0) {
            Com_Printf("flow edit: no fire jet, steam vent or steam blast at the crosshair - \"flow edit list\"\n");
            if (num)
                fe_list(num);
            return;
        }
    }
    if (fe.open)
        fe_close();
    fe_open(target);
}

void CL_FlowEditInit(void)
{
    flow_edit_cursor_speed = Cvar_Get("flow_edit_cursor_speed", "1", CVAR_ARCHIVE);
    Cmd_AddCommand("flow", CL_Flow_f);
    fe.edit = -1;
    fe.drag = fe.typing = -1;
}
