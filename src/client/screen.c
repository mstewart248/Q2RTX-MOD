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
// cl_scrn.c -- master for refresh, status bar, console, chat, notify, etc

#include "client.h"
#include "refresh/images.h"

#define STAT_PICS       11
#define STAT_MINUS      (STAT_PICS - 1)  // num frame for '-' stats digit

static struct {
    bool        initialized;        // ready to draw

    qhandle_t   crosshair_pic;
    int         crosshair_width, crosshair_height;
    color_t     crosshair_color;

    qhandle_t   pause_pic;
    int         pause_width, pause_height;

    qhandle_t   loading_pic;
    int         loading_width, loading_height;
    bool        draw_loading;

    qhandle_t   sb_pics[2][STAT_PICS];
    qhandle_t   inven_pic;
    qhandle_t   field_pic;

    qhandle_t   backtile_pic;

    qhandle_t   net_pic;
    qhandle_t   font_pic;

    int         hud_width, hud_height;
    float       hud_scale;
    float       hud_alpha;
} scr;

cvar_t   *scr_viewsize;
static cvar_t   *scr_centertime;
static cvar_t   *scr_showpause;
#if USE_DEBUG
static cvar_t   *scr_showstats;
static cvar_t   *scr_showpmove;
#endif
static cvar_t   *scr_showturtle;
static cvar_t   *scr_showitemname;
static cvar_t   *scr_health_bars;
static cvar_t   *cl_rerelease_hud;

// Quake III's HUD (hud_q3.c): Q3HUD_* bits while it is up, for the status bar
// program to leave out what it drew; the top of its status bar, for the
// weapon bar to sit above, 0 when it is not up
static int      scr_q3_hud;
static int      scr_q3_bar_top;

static cvar_t   *cl_weaponbar;
static cvar_t   *cl_weaponbar_time;
static cvar_t   *cl_weaponbar_hold;
static cvar_t   *cl_weaponbar_grace;

static cvar_t   *cl_itemwheel;
static cvar_t   *cl_itemwheel_sens;
static cvar_t   *cl_itemwheel_x;
static cvar_t   *cl_itemwheel_slowmo;
static cvar_t   *cl_itemwheel_blur;

static cvar_t   *scr_draw2d;
static cvar_t   *scr_lag_x;
static cvar_t   *scr_lag_y;
static cvar_t   *scr_lag_draw;
static cvar_t   *scr_lag_min;
static cvar_t   *scr_lag_max;
static cvar_t   *scr_alpha;
static cvar_t   *scr_fps;

static cvar_t   *scr_demobar;
static cvar_t   *scr_font;
static cvar_t   *scr_scale;

static cvar_t   *scr_crosshair;

static cvar_t   *scr_chathud;
static cvar_t   *scr_chathud_lines;
static cvar_t   *scr_chathud_time;
static cvar_t   *scr_chathud_x;
static cvar_t   *scr_chathud_y;

static cvar_t   *ch_health;
static cvar_t   *ch_red;
static cvar_t   *ch_green;
static cvar_t   *ch_blue;
static cvar_t   *ch_alpha;

static cvar_t   *ch_scale;
static cvar_t   *ch_x;
static cvar_t   *ch_y;

vrect_t     scr_vrect;      // position of render window on screen

// the rerelease HUD extras, see SCR_DrawHitMarker and SCR_DrawDamageIndicators;
// sizes are virtual pixels, measured off rerelease screenshots
#define RHUD_RED            MakeColor(160, 16, 8, 255)  // the rerelease's marker and indicator red
#define HIT_MARKER_SIZE     40      // the 48x48 pic, drawn this big
#define HIT_MARKER_HOLD     200     // ms the hit marker stays fully up
#define HIT_MARKER_FADE     300     // then takes this long to fade
#define DAMAGE_IND_RADIUS   106     // crosshair to the middle of the bar
#define DAMAGE_IND_WIDTH    5
#define DAMAGE_IND_LENGTH   24
#define DAMAGE_IND_HOLD     1000    // ms a damage indicator stays fully up
#define DAMAGE_IND_FADE     500     // then takes this long to fade
#define DAMAGE_IND_MERGE    0.94f   // cos 20 degrees: closer than this is the same source
#define MAX_SCR_DAMAGE_IND  8

static struct {
    qhandle_t   marker_pic;
    qhandle_t   damage_pic;

    int         marker_frame;       // the last cl.frame.number looked at
    unsigned    marker_time;        // cls.realtime of the last hit, 0 = none

    struct {
        vec3_t      dir;            // from the player towards the source
        int         bits;           // DI_*
        unsigned    time;           // cls.realtime of the last hit from there, 0 = free
    } ind[MAX_SCR_DAMAGE_IND];
} rhud;

static const char *const sb_nums[2][STAT_PICS] = {
    {
        "num_0", "num_1", "num_2", "num_3", "num_4", "num_5",
        "num_6", "num_7", "num_8", "num_9", "num_minus"
    },
    {
        "anum_0", "anum_1", "anum_2", "anum_3", "anum_4", "anum_5",
        "anum_6", "anum_7", "anum_8", "anum_9", "anum_minus"
    }
};

const uint32_t colorTable[8] = {
    U32_BLACK, U32_RED, U32_GREEN, U32_YELLOW,
    U32_BLUE, U32_CYAN, U32_MAGENTA, U32_WHITE
};

/*
===============================================================================

UTILS

===============================================================================
*/

#define SCR_DrawString(x, y, flags, string) \
    SCR_DrawStringEx(x, y, flags, MAX_STRING_CHARS, string, scr.font_pic)

/*
==============
SCR_DrawStringEx
==============
*/
int SCR_DrawStringEx(int x, int y, int flags, size_t maxlen,
                     const char *s, qhandle_t font)
{
    size_t len = strlen(s);

    if (len > maxlen) {
        len = maxlen;
    }

    if ((flags & UI_CENTER) == UI_CENTER) {
        x -= len * CHAR_WIDTH / 2;
    } else if (flags & UI_RIGHT) {
        x -= len * CHAR_WIDTH;
    }

    return R_DrawString(x, y, flags, maxlen, s, font);
}


/*
==============
SCR_DrawStringMulti
==============
*/
void SCR_DrawStringMulti(int x, int y, int flags, size_t maxlen,
                         const char *s, qhandle_t font)
{
    char    *p;
    size_t  len;

    while (*s) {
        p = strchr(s, '\n');
        if (!p) {
            SCR_DrawStringEx(x, y, flags, maxlen, s, font);
            break;
        }

        len = p - s;
        if (len > maxlen) {
            len = maxlen;
        }
        SCR_DrawStringEx(x, y, flags, len, s, font);

        y += CHAR_HEIGHT;
        s = p + 1;
    }
}


/*
=================
SCR_FadeAlpha
=================
*/
float SCR_FadeAlpha(unsigned startTime, unsigned visTime, unsigned fadeTime)
{
    float alpha;
    unsigned timeLeft, delta = cls.realtime - startTime;

    if (delta >= visTime) {
        return 0;
    }

    if (fadeTime > visTime) {
        fadeTime = visTime;
    }

    alpha = 1;
    timeLeft = visTime - delta;
    if (timeLeft < fadeTime) {
        alpha = (float)timeLeft / fadeTime;
    }

    return alpha;
}

bool SCR_ParseColor(const char *s, color_t *color)
{
    int i;
    int c[8];

    // parse generic color
    if (*s == '#') {
        s++;
        for (i = 0; s[i]; i++) {
            if (i == 8) {
                return false;
            }
            c[i] = Q_charhex(s[i]);
            if (c[i] == -1) {
                return false;
            }
        }

        switch (i) {
        case 3:
            color->u8[0] = c[0] | (c[0] << 4);
            color->u8[1] = c[1] | (c[1] << 4);
            color->u8[2] = c[2] | (c[2] << 4);
            color->u8[3] = 255;
            break;
        case 6:
            color->u8[0] = c[1] | (c[0] << 4);
            color->u8[1] = c[3] | (c[2] << 4);
            color->u8[2] = c[5] | (c[4] << 4);
            color->u8[3] = 255;
            break;
        case 8:
            color->u8[0] = c[1] | (c[0] << 4);
            color->u8[1] = c[3] | (c[2] << 4);
            color->u8[2] = c[5] | (c[4] << 4);
            color->u8[3] = c[7] | (c[6] << 4);
            break;
        default:
            return false;
        }

        return true;
    }

    // parse name or index
    i = Com_ParseColor(s, COLOR_WHITE);
    if (i == COLOR_NONE) {
        return false;
    }

    color->u32 = colorTable[i];
    return true;
}

/*
===============================================================================

BAR GRAPHS

===============================================================================
*/

static void draw_percent_bar(int percent, bool paused, int framenum)
{
    char buffer[16];
    int x, w;
    size_t len;

    scr.hud_height -= CHAR_HEIGHT;

    w = scr.hud_width * percent / 100;

    R_DrawFill8(0, scr.hud_height, w, CHAR_HEIGHT, 4);
    R_DrawFill8(w, scr.hud_height, scr.hud_width - w, CHAR_HEIGHT, 0);

    len = Q_scnprintf(buffer, sizeof(buffer), "%d%%", percent);
    x = (scr.hud_width - len * CHAR_WIDTH) / 2;
    R_DrawString(x, scr.hud_height, 0, MAX_STRING_CHARS, buffer, scr.font_pic);

    if (scr_demobar->integer > 1) {
        int sec = framenum / 10;
        int min = sec / 60; sec %= 60;

        Q_scnprintf(buffer, sizeof(buffer), "%d:%02d.%d", min, sec, framenum % 10);
        R_DrawString(0, scr.hud_height, 0, MAX_STRING_CHARS, buffer, scr.font_pic);
    }

    if (paused) {
        SCR_DrawString(scr.hud_width, scr.hud_height, UI_RIGHT, "[PAUSED]");
    }
}

static void SCR_DrawDemo(void)
{
#if USE_MVD_CLIENT
    int percent;
    bool paused;
    int framenum;
#endif

    if (!scr_demobar->integer) {
        return;
    }

    if (cls.demo.playback) {
        if (cls.demo.file_size) {
            draw_percent_bar(
                cls.demo.file_percent,
                sv_paused->integer &&
                cl_paused->integer &&
                scr_showpause->integer == 2,
                cls.demo.frames_read);
        }
        return;
    }

#if USE_MVD_CLIENT
    if (sv_running->integer != ss_broadcast) {
        return;
    }

    if ((percent = MVD_GetDemoPercent(&paused, &framenum)) == -1) {
        return;
    }

    if (sv_paused->integer && cl_paused->integer && scr_showpause->integer == 2) {
        paused = true;
    }

    draw_percent_bar(percent, paused, framenum);
#endif
}

/*
===============================================================================

CENTER PRINTING

===============================================================================
*/

// [rerelease] center prints type themselves out a character at a time and
// queue up behind each other, up to four, instead of the newest one wiping
// whatever was still on screen. Each stays scr_centertime seconds after its
// last character is out.
#define MAX_CENTER_PRINTS   4
#define MAX_CENTER_LINES    32

typedef struct {
    char        text[MAX_STRING_CHARS];     // as received, binds expanded
    char        lines[MAX_STRING_CHARS];    // the same, cut at each newline
    int         line_start[MAX_CENTER_LINES];
    int         num_lines;                  // 0 = free slot
    int         current_line;               // the line being typed
    int         line_count;                 // characters of it typed so far
    bool        finished;                   // all typed, now counting down
    unsigned    time_tick;                  // cls.realtime of the next character
    unsigned    time_off;                   // cls.realtime it goes away, once finished
} centerprint_t;

static centerprint_t    scr_centers[MAX_CENTER_PRINTS];
static int              scr_center_index = -1;  // the one on screen, -1 = none
static int              scr_center_last = -1;   // the one queued most recently

static cvar_t   *scr_printspeed;

/*
==============
SCR_KeyForCommand

Writes the display name of the first key bound to `command`. False if it is
unbound.
==============
*/
static bool SCR_KeyForCommand(const char *command, char *out, size_t outsize)
{
    // The wheels are real commands now, but a player who never bound them
    // still opens the equipment wheel with the inventory key, so that is the
    // key a "%bind:+wheel2" prompt falls back to.
    static const char *const aliases[][2] = {
        { "+wheel",  "inven" },
        { "+wheel1", "inven" },
        { "+wheel2", "inven" },
    };
    const char *key;
    int i;

    key = Key_GetBinding(command);
    for (i = 0; !*key && i < q_countof(aliases); i++) {
        if (!Q_stricmp(command, aliases[i][0]))
            key = Key_GetBinding(aliases[i][1]);
    }
    if (!*key)
        return false;

    // the K_* names are already upper case; a plain ascii key is not
    Q_strlcpy(out, key, outsize);
    for (i = 0; out[i]; i++)
        out[i] = Q_toupper(out[i]);

    return true;
}

/*
==============
SCR_ExpandBinds

The rerelease prefixes some center prints with one or more
"%bind:<command>:<purpose>%" groups - a prompt naming the key the player
should press. The game library has already turned the purpose into display
text; only the client knows the binding, so the key goes in here.

The groups are stripped off the front and re-emitted underneath the message as
"[KEY] purpose", which is where the rerelease HUD draws them. An unbound
command keeps its purpose line without a key rather than losing the hint.
==============
*/
static void SCR_ExpandBinds(const char *in, char *out, size_t outsize)
{
    char    hints[MAX_STRING_CHARS];
    size_t  n = 0;

    hints[0] = 0;

    while (!strncmp(in, "%bind:", 6)) {
        const char  *body = in + 6;
        const char  *end = strchr(body, '%');
        const char  *colon, *purpose;
        char        command[64], key[32], one[MAX_STRING_CHARS];
        bool        bound;
        size_t      len;

        if (!end)
            break;

        colon = memchr(body, ':', end - body);
        len = (colon ? colon : end) - body;
        if (len >= sizeof(command))
            len = sizeof(command) - 1;
        memcpy(command, body, len);
        command[len] = 0;

        purpose = colon ? colon + 1 : end;
        bound = SCR_KeyForCommand(command, key, sizeof(key));

        one[0] = 0;
        if (bound && purpose < end)
            Q_snprintf(one, sizeof(one), "\n[%s] %.*s", key, (int)(end - purpose), purpose);
        else if (bound)
            Q_snprintf(one, sizeof(one), "\nPress [%s]", key);
        else if (purpose < end)
            Q_snprintf(one, sizeof(one), "\n%.*s", (int)(end - purpose), purpose);

        if (one[0] && n < sizeof(hints) - 1)
            n += Q_strlcpy(hints + n, one, sizeof(hints) - n);
        if (n >= sizeof(hints))
            n = sizeof(hints) - 1;

        in = end + 1;
    }

    Q_strlcpy(out, in, outsize);
    if (hints[0]) {
        Q_strlcat(out, "\n", outsize);      // blank line between text and hints
        Q_strlcat(out, hints, outsize);
    }
}

/*
==============
SCR_CenterPrint

Called for important messages that should stay in the center of the screen
for a few moments
==============
*/
static unsigned SCR_CenterTime(void)
{
    return Cvar_ClampValue(scr_centertime, 0.3f, 10.0f) * 1000;
}

// The slot a new print goes in, as the rerelease picks it: the first free one
// after the print on screen, or, with all four taken, the one on screen itself,
// which is then overwritten and the queue moves on to the oldest waiting.
static centerprint_t *SCR_QueueCenterPrint(void)
{
    centerprint_t   *c;
    int             i;

    if (scr_center_index < 0) {
        scr_center_index = 0;
        for (i = 1; i < MAX_CENTER_PRINTS; i++)
            scr_centers[i].num_lines = 0;
        scr_center_last = 0;
        return &scr_centers[0];
    }

    for (i = 1; i < MAX_CENTER_PRINTS; i++) {
        int n = (scr_center_index + i) % MAX_CENTER_PRINTS;
        if (!scr_centers[n].num_lines) {
            scr_center_last = n;
            return &scr_centers[n];
        }
    }

    c = &scr_centers[scr_center_index];
    scr_center_last = scr_center_index;
    scr_center_index = (scr_center_index + 1) % MAX_CENTER_PRINTS;
    return c;
}

static void SCR_ClearCenterPrints(void)
{
    memset(scr_centers, 0, sizeof(scr_centers));
    scr_center_index = scr_center_last = -1;
}

void SCR_CenterPrint(const char *str)
{
    char            expanded[MAX_STRING_CHARS];
    centerprint_t   *c;
    char            *s;

    SCR_ExpandBinds(str, expanded, sizeof(expanded));

    // nothing to print clears the screen, as it always did
    if (!expanded[0]) {
        SCR_ClearCenterPrints();
        return;
    }

    // The same message again while it is still queued or showing - a locked
    // door told twice - only keeps it up longer. It is not typed out again.
    if (scr_center_last >= 0 && scr_centers[scr_center_last].num_lines &&
        !strcmp(scr_centers[scr_center_last].text, expanded)) {
        c = &scr_centers[scr_center_last];
        if (c->finished)
            c->time_off = cls.realtime + SCR_CenterTime();
        return;
    }

    c = SCR_QueueCenterPrint();
    memset(c, 0, sizeof(*c));
    Q_strlcpy(c->text, expanded, sizeof(c->text));
    Q_strlcpy(c->lines, expanded, sizeof(c->lines));

    for (s = c->lines; c->num_lines < MAX_CENTER_LINES; ) {
        c->line_start[c->num_lines++] = s - c->lines;
        s = strchr(s, '\n');
        if (!s)
            break;
        *s++ = 0;
    }

    c->time_tick = cls.realtime;

    // echo it to the console
    Com_Printf("%s\n", expanded);
    Con_ClearNotify_f();
}

// Type out every character that has come due, so a low frame rate puts out
// several at once instead of slowing the typing down. scr_printspeed is the
// time per character; 0 prints the whole message at once.
static void SCR_TypeCenterPrint(centerprint_t *c)
{
    unsigned    step = Cvar_ClampValue(scr_printspeed, 0, 1) * 1000;
    int         len;

    if (!step && !c->finished) {
        c->current_line = c->num_lines - 1;
        c->line_count = strlen(c->lines + c->line_start[c->current_line]);
        c->finished = true;
        c->time_off = cls.realtime + SCR_CenterTime();
    }

    while (!c->finished && (int)(cls.realtime - c->time_tick) >= 0) {
        len = strlen(c->lines + c->line_start[c->current_line]);

        // like the rerelease, a finished line holds the cursor for one tick
        if (c->line_count < len) {
            c->line_count++;
        } else if (c->current_line + 1 < c->num_lines) {
            c->current_line++;
            c->line_count = 0;
        } else {
            c->finished = true;
            c->time_off = cls.realtime + SCR_CenterTime();
        }
        c->time_tick += step;
    }
}

static void SCR_DrawCenterString(void)
{
    centerprint_t   *c;
    float           alpha;
    int             i, x, y, next;

    if (scr_center_index < 0)
        return;

    // the rerelease holds them back while the end of unit table is up; they
    // would land on top of it
    if ((cl.frame.ps.stats[STAT_LAYOUTS] & 1) && strstr(cl.layout, "draw_table"))
        return;

    c = &scr_centers[scr_center_index];

    // ran out of time; on to the next one in the queue, if there is one
    if (c->finished && (int)(cls.realtime - c->time_off) >= 0) {
        c->num_lines = 0;
        next = (scr_center_index + 1) % MAX_CENTER_PRINTS;
        if (!scr_centers[next].num_lines) {
            scr_center_index = scr_center_last = -1;
            return;
        }
        scr_center_index = next;
        c = &scr_centers[next];
        c->current_line = c->line_count = 0;
        c->time_tick = cls.realtime;
    }

    SCR_TypeCenterPrint(c);

    // fade over the last 300 ms
    alpha = 1;
    if (c->finished && c->time_off - cls.realtime < 300)
        alpha = (c->time_off - cls.realtime) / 300.0f;

    R_SetAlpha(alpha * scr_alpha->value);

    // up top while a layout or the inventory is open, as the rerelease does
    if (cl.frame.ps.stats[STAT_LAYOUTS] & 3)
        y = 8;
    else if (c->num_lines <= 4)
        y = scr.hud_height * 0.2f;
    else
        y = 48;

    for (i = 0; i < c->num_lines; i++, y += CHAR_HEIGHT) {
        const char  *line = c->lines + c->line_start[i];
        size_t      len = strlen(line);

        if (i == c->current_line && !c->finished)
            len = c->line_count;

        // each line centred on what is typed of it so far, as the rerelease
        // does, so a line grows out from the middle
        if (len)
            x = SCR_DrawStringEx(scr.hud_width / 2, y, UI_CENTER, len, line, scr.font_pic);
        else
            x = scr.hud_width / 2;

        if (i == c->current_line) {
            // the blinking cursor
            R_DrawChar(x, y, 0, 10 + ((cls.realtime >> 8) & 1), scr.font_pic);
            break;
        }
    }

    R_SetAlpha(scr_alpha->value);
}

/*
===============================================================================

QUAKE III'S FRAG MESSAGE

"You fragged Crash", and under it "Tied for 2nd place with 5" (cg_event.c
CG_Obituary, CG_PlaceString): the game's q3_frag (g_sp.c SP_FragMessage), for
a player with Quake III's guns. Quake III puts it up at once and the next one
replaces it, so it has a slot of its own, not the typed-out queue above: 3 s
(cg_centertime), the last 200 ms fading, at 30% of the screen's height. The
place in Quake III's colours - 1st blue, 2nd red, 3rd yellow.

===============================================================================
*/

static struct {
    char        name[32];
    int         place;          // 0: a team game, the name alone
    bool        tied;
    int         score;
    unsigned    time_off;       // 0 = nothing up
} scr_q3frag;

static void SCR_Q3Frag_f(void)
{
    if (Cmd_Argc() < 2)
        return;
    Q_strlcpy(scr_q3frag.name, Cmd_Argv(1), sizeof(scr_q3frag.name));
    scr_q3frag.place = Cmd_Argc() >= 5 ? atoi(Cmd_Argv(2)) : 0;
    scr_q3frag.tied = Cmd_Argc() >= 5 && atoi(Cmd_Argv(3));
    scr_q3frag.score = Cmd_Argc() >= 5 ? atoi(Cmd_Argv(4)) : 0;
    scr_q3frag.time_off = cls.realtime + 3000;
}

static void SCR_DrawQ3Frag(void)
{
    char        line[MAX_QPATH], place[16];
    const char  *tied = scr_q3frag.tied ? "Tied for " : "";
    char        rest[32];
    int         left = (int)(scr_q3frag.time_off - cls.realtime);
    int         x, y, rank = scr_q3frag.place;
    float       alpha = 1;
    color_t     color;

    if (!scr_q3frag.time_off)
        return;
    if (left <= 0 || left > 3000 || cls.state != ca_active) {
        scr_q3frag.time_off = 0;
        return;
    }
    if (left < 200)
        alpha = left / 200.0f;
    alpha *= scr_alpha->value;

    y = scr.hud_height * 0.30f;
    R_SetAlpha(alpha);
    Q_snprintf(line, sizeof(line), "You fragged %s", scr_q3frag.name);
    SCR_DrawStringEx(scr.hud_width / 2, y, UI_CENTER, MAX_STRING_CHARS, line, scr.font_pic);

    if (rank > 0) {
        if (rank == 1 || rank == 2 || rank == 3)
            Q_snprintf(place, sizeof(place), "%s", rank == 1 ? "1st" : rank == 2 ? "2nd" : "3rd");
        else if (rank >= 11 && rank <= 13)
            Q_snprintf(place, sizeof(place), "%ith", rank);
        else if (rank % 10 == 1)
            Q_snprintf(place, sizeof(place), "%ist", rank);
        else if (rank % 10 == 2)
            Q_snprintf(place, sizeof(place), "%ind", rank);
        else if (rank % 10 == 3)
            Q_snprintf(place, sizeof(place), "%ird", rank);
        else
            Q_snprintf(place, sizeof(place), "%ith", rank);
        Q_snprintf(rest, sizeof(rest), " place with %i", scr_q3frag.score);

        // centred as one line, drawn in three pieces for the place's colour
        y += CHAR_HEIGHT;
        x = scr.hud_width / 2 - (int)(strlen(tied) + strlen(place) + strlen(rest)) * CHAR_WIDTH / 2;
        x = R_DrawString(x, y, 0, MAX_STRING_CHARS, tied, scr.font_pic);
        if (rank <= 3) {
            color.u32 = rank == 1 ? U32_BLUE : rank == 2 ? U32_RED : U32_YELLOW;
            color.u8[3] = (byte)(alpha * 255);
            R_SetColor(color.u32);
        }
        x = R_DrawString(x, y, 0, MAX_STRING_CHARS, place, scr.font_pic);
        R_ClearColor();
        R_SetAlpha(alpha);
        R_DrawString(x, y, 0, MAX_STRING_CHARS, rest, scr.font_pic);
    }

    R_ClearColor();
    R_SetAlpha(scr_alpha->value);
}

/*
===============================================================================

LAGOMETER

===============================================================================
*/

#define LAG_WIDTH   48
#define LAG_HEIGHT  48

#define LAG_CRIT_BIT    (1U << 31)
#define LAG_WARN_BIT    (1U << 30)

#define LAG_BASE    0xD5
#define LAG_WARN    0xDC
#define LAG_CRIT    0xF2

static struct {
    unsigned samples[LAG_WIDTH];
    unsigned head;
} lag;

void SCR_LagClear(void)
{
    lag.head = 0;
}

void SCR_LagSample(void)
{
    int i = cls.netchan->incoming_acknowledged & CMD_MASK;
    client_history_t *h = &cl.history[i];
    unsigned ping;

    h->rcvd = cls.realtime;
    if (!h->cmdNumber || h->rcvd < h->sent) {
        return;
    }

    ping = h->rcvd - h->sent;
    for (i = 0; i < cls.netchan->dropped; i++) {
        lag.samples[lag.head % LAG_WIDTH] = ping | LAG_CRIT_BIT;
        lag.head++;
    }

    if (cl.frameflags & FF_SUPPRESSED) {
        ping |= LAG_WARN_BIT;
    }
    lag.samples[lag.head % LAG_WIDTH] = ping;
    lag.head++;
}

static void SCR_LagDraw(int x, int y)
{
    int i, j, v, c, v_min, v_max, v_range;

    v_min = Cvar_ClampInteger(scr_lag_min, 0, LAG_HEIGHT * 10);
    v_max = Cvar_ClampInteger(scr_lag_max, 0, LAG_HEIGHT * 10);

    v_range = v_max - v_min;
    if (v_range < 1)
        return;

    for (i = 0; i < LAG_WIDTH; i++) {
        j = lag.head - i - 1;
        if (j < 0) {
            break;
        }

        v = lag.samples[j % LAG_WIDTH];

        if (v & LAG_CRIT_BIT) {
            c = LAG_CRIT;
        } else if (v & LAG_WARN_BIT) {
            c = LAG_WARN;
        } else {
            c = LAG_BASE;
        }

        v &= ~(LAG_WARN_BIT | LAG_CRIT_BIT);
        v = (v - v_min) * LAG_HEIGHT / v_range;
        clamp(v, 0, LAG_HEIGHT);

        R_DrawFill8(x + LAG_WIDTH - i - 1, y + LAG_HEIGHT - v, 1, v, c);
    }
}

static void SCR_DrawNet(void)
{
    int x = scr_lag_x->integer;
    int y = scr_lag_y->integer;

    if (x < 0) {
        x += scr.hud_width - LAG_WIDTH + 1;
    }
    if (y < 0) {
        y += scr.hud_height - LAG_HEIGHT + 1;
    }

    // draw ping graph
    if (scr_lag_draw->integer) {
        if (scr_lag_draw->integer > 1) {
            R_DrawFill8(x, y, LAG_WIDTH, LAG_HEIGHT, 4);
        }
        SCR_LagDraw(x, y);
    }

    // draw phone jack
    if (cls.netchan && cls.netchan->outgoing_sequence - cls.netchan->incoming_acknowledged >= CMD_BACKUP) {
        if ((cls.realtime >> 8) & 3) {
            R_DrawStretchPic(x, y, LAG_WIDTH, LAG_HEIGHT, scr.net_pic);
        }
    }
}


/*
===============================================================================

DRAW OBJECTS

===============================================================================
*/

typedef struct {
    list_t          entry;
    int             x, y;
    cvar_t          *cvar;
    cmd_macro_t     *macro;
    int             flags;
    color_t         color;
} drawobj_t;

#define FOR_EACH_DRAWOBJ(obj) \
    LIST_FOR_EACH(drawobj_t, obj, &scr_objects, entry)
#define FOR_EACH_DRAWOBJ_SAFE(obj, next) \
    LIST_FOR_EACH_SAFE(drawobj_t, obj, next, &scr_objects, entry)

static LIST_DECL(scr_objects);

static void SCR_Color_g(genctx_t *ctx)
{
    int color;

    for (color = 0; color < 10; color++)
        Prompt_AddMatch(ctx, colorNames[color]);
}

static void SCR_Draw_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        Cvar_Variable_g(ctx);
        Cmd_Macro_g(ctx);
    } else if (argnum == 4) {
        SCR_Color_g(ctx);
    }
}

// draw cl_fps -1 80
static void SCR_Draw_f(void)
{
    int x, y;
    const char *s, *c;
    drawobj_t *obj;
    cmd_macro_t *macro;
    cvar_t *cvar;
    color_t color;
    int flags;
    int argc = Cmd_Argc();

    if (argc == 1) {
        if (LIST_EMPTY(&scr_objects)) {
            Com_Printf("No draw strings registered.\n");
            return;
        }
        Com_Printf("Name               X    Y\n"
                   "--------------- ---- ----\n");
        FOR_EACH_DRAWOBJ(obj) {
            s = obj->macro ? obj->macro->name : obj->cvar->name;
            Com_Printf("%-15s %4d %4d\n", s, obj->x, obj->y);
        }
        return;
    }

    if (argc < 4) {
        Com_Printf("Usage: %s <name> <x> <y> [color]\n", Cmd_Argv(0));
        return;
    }

    color.u32 = U32_BLACK;
    flags = UI_IGNORECOLOR;

    s = Cmd_Argv(1);
    x = atoi(Cmd_Argv(2));
    y = atoi(Cmd_Argv(3));

    if (x < 0) {
        flags |= UI_RIGHT;
    }

    if (argc > 4) {
        c = Cmd_Argv(4);
        if (!strcmp(c, "alt")) {
            flags |= UI_ALTCOLOR;
        } else if (strcmp(c, "none")) {
            if (!SCR_ParseColor(c, &color)) {
                Com_Printf("Unknown color '%s'\n", c);
                return;
            }
            flags &= ~UI_IGNORECOLOR;
        }
    }

    cvar = NULL;
    macro = Cmd_FindMacro(s);
    if (!macro) {
        cvar = Cvar_WeakGet(s);
    }

    FOR_EACH_DRAWOBJ(obj) {
        if (obj->macro == macro && obj->cvar == cvar) {
            obj->x = x;
            obj->y = y;
            obj->flags = flags;
            obj->color.u32 = color.u32;
            return;
        }
    }

    obj = Z_Malloc(sizeof(*obj));
    obj->x = x;
    obj->y = y;
    obj->cvar = cvar;
    obj->macro = macro;
    obj->flags = flags;
    obj->color.u32 = color.u32;

    List_Append(&scr_objects, &obj->entry);
}

static void SCR_Draw_g(genctx_t *ctx)
{
    drawobj_t *obj;
    const char *s;

    if (LIST_EMPTY(&scr_objects)) {
        return;
    }

    Prompt_AddMatch(ctx, "all");

    FOR_EACH_DRAWOBJ(obj) {
        s = obj->macro ? obj->macro->name : obj->cvar->name;
        Prompt_AddMatch(ctx, s);
    }
}

static void SCR_UnDraw_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        SCR_Draw_g(ctx);
    }
}

static void SCR_UnDraw_f(void)
{
    char *s;
    drawobj_t *obj, *next;
    cmd_macro_t *macro;
    cvar_t *cvar;

    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s <name>\n", Cmd_Argv(0));
        return;
    }

    if (LIST_EMPTY(&scr_objects)) {
        Com_Printf("No draw strings registered.\n");
        return;
    }

    s = Cmd_Argv(1);
    if (!strcmp(s, "all")) {
        FOR_EACH_DRAWOBJ_SAFE(obj, next) {
            Z_Free(obj);
        }
        List_Init(&scr_objects);
        Com_Printf("Deleted all draw strings.\n");
        return;
    }

    cvar = NULL;
    macro = Cmd_FindMacro(s);
    if (!macro) {
        cvar = Cvar_WeakGet(s);
    }

    FOR_EACH_DRAWOBJ_SAFE(obj, next) {
        if (obj->macro == macro && obj->cvar == cvar) {
            List_Remove(&obj->entry);
            Z_Free(obj);
            return;
        }
    }

    Com_Printf("Draw string '%s' not found.\n", s);
}

static void SCR_DrawObjects(void)
{
    char buffer[MAX_QPATH];
    int x, y;
    drawobj_t *obj;

    FOR_EACH_DRAWOBJ(obj) {
        x = obj->x;
        y = obj->y;
        if (x < 0) {
            x += scr.hud_width + 1;
        }
        if (y < 0) {
            y += scr.hud_height - CHAR_HEIGHT + 1;
        }
        if (!(obj->flags & UI_IGNORECOLOR)) {
            R_SetColor(obj->color.u32);
        }
        if (obj->macro) {
            obj->macro->function(buffer, sizeof(buffer));
            SCR_DrawString(x, y, obj->flags, buffer);
        } else {
            SCR_DrawString(x, y, obj->flags, obj->cvar->string);
        }
        if (!(obj->flags & UI_IGNORECOLOR)) {
            R_ClearColor();
            R_SetAlpha(scr_alpha->value);
        }
    }
}

extern int CL_GetFps(void);
extern int CL_GetResolutionScale(void);
extern int CL_GetPresentedFramesPerRender(void);

static void SCR_DrawFPS(void)
{
	if (scr_fps->integer == 0)
		return;

	int fps = R_FPS;
	int scale = CL_GetResolutionScale();

	/* R_FPS counts RENDERED frames. With frame generation each of those becomes
	   several presents, so report both: what the engine renders, and what the display
	   actually receives. Without this the counter shows half (or a sixth) of the
	   presented rate and frame generation looks like it is doing nothing. */
	int per_render = CL_GetPresentedFramesPerRender();

	char buffer[MAX_QPATH];
	if (scr_fps->integer == 2 && CL_PathTraced())    // both report it (DRS, pt_dlss)
		Q_snprintf(buffer, MAX_QPATH, "%d FPS at %3d%%", fps, scale);
	else
		Q_snprintf(buffer, MAX_QPATH, "%d FPS", fps);

	if (per_render > 1 && CL_PathTraced()) {    // both RTX renderers generate frames
		char fg_buffer[MAX_QPATH];
		Q_snprintf(fg_buffer, MAX_QPATH, "%s -> %d presented (%dx FG)",
			buffer, fps * per_render, per_render);
		memcpy(buffer, fg_buffer, sizeof(buffer));
	}

	int x = scr.hud_width - 2;
	int y = 1;

	R_SetColor(~0u);
	SCR_DrawString(x, y, UI_RIGHT, buffer);
}

/*
===============================================================================

CHAT HUD

===============================================================================
*/

#define MAX_CHAT_TEXT       150
#define MAX_CHAT_LINES      32
#define CHAT_LINE_MASK      (MAX_CHAT_LINES - 1)

typedef struct {
    char        text[MAX_CHAT_TEXT];
    unsigned    time;
} chatline_t;

static chatline_t   scr_chatlines[MAX_CHAT_LINES];
static unsigned     scr_chathead;

void SCR_ClearChatHUD_f(void)
{
    memset(scr_chatlines, 0, sizeof(scr_chatlines));
    scr_chathead = 0;
}

void SCR_AddToChatHUD(const char *text)
{
    chatline_t *line;
    char *p;

    line = &scr_chatlines[scr_chathead++ & CHAT_LINE_MASK];
    Q_strlcpy(line->text, text, sizeof(line->text));
    line->time = cls.realtime;

    p = strrchr(line->text, '\n');
    if (p)
        *p = 0;
}

static void SCR_DrawChatHUD(void)
{
    int x, y, i, lines, flags, step;
    float alpha;
    chatline_t *line;

    if (scr_chathud->integer == 0)
        return;

    x = scr_chathud_x->integer;
    y = scr_chathud_y->integer;

    if (scr_chathud->integer == 2)
        flags = UI_ALTCOLOR;
    else
        flags = 0;

    if (x < 0) {
        x += scr.hud_width + 1;
        flags |= UI_RIGHT;
    } else {
        flags |= UI_LEFT;
    }

    if (y < 0) {
        y += scr.hud_height - CHAR_HEIGHT + 1;
        step = -CHAR_HEIGHT;
    } else {
        step = CHAR_HEIGHT;
    }

    lines = scr_chathud_lines->integer;
    if (lines > scr_chathead)
        lines = scr_chathead;

    for (i = 0; i < lines; i++) {
        line = &scr_chatlines[(scr_chathead - i - 1) & CHAT_LINE_MASK];

        if (scr_chathud_time->integer) {
            alpha = SCR_FadeAlpha(line->time, scr_chathud_time->integer, 1000);
            if (!alpha)
                break;

            R_SetAlpha(alpha * scr_alpha->value);
            SCR_DrawString(x, y, flags, line->text);
            R_SetAlpha(scr_alpha->value);
        } else {
            SCR_DrawString(x, y, flags, line->text);
        }

        y += step;
    }
}

/*
===============================================================================

DEBUG STUFF

===============================================================================
*/

static void SCR_DrawTurtle(void)
{
    int x, y;

    if (scr_showturtle->integer <= 0)
        return;

    if (!cl.frameflags)
        return;

    x = CHAR_WIDTH;
    y = scr.hud_height - 11 * CHAR_HEIGHT;

#define DF(f) \
    if (cl.frameflags & FF_##f) { \
        SCR_DrawString(x, y, UI_ALTCOLOR, #f); \
        y += CHAR_HEIGHT; \
    }

    if (scr_showturtle->integer > 1) {
        DF(SUPPRESSED)
    }
    DF(CLIENTPRED)
    if (scr_showturtle->integer > 1) {
        DF(CLIENTDROP)
        DF(SERVERDROP)
    }
    DF(BADFRAME)
    DF(OLDFRAME)
    DF(OLDENT)
    DF(NODELTA)

#undef DF
}

#if USE_DEBUG

static void SCR_DrawDebugStats(void)
{
    char buffer[MAX_QPATH];
    int i, j;
    int x, y;

    j = scr_showstats->integer;
    if (j <= 0)
        return;

    if (j > MAX_STATS)
        j = MAX_STATS;

    x = CHAR_WIDTH;
    y = (scr.hud_height - j * CHAR_HEIGHT) / 2;
    for (i = 0; i < j; i++) {
        Q_snprintf(buffer, sizeof(buffer), "%2d: %d", i, cl.frame.ps.stats[i]);
        if (cl.oldframe.ps.stats[i] != cl.frame.ps.stats[i]) {
            R_SetColor(U32_RED);
        }
        R_DrawString(x, y, 0, MAX_STRING_CHARS, buffer, scr.font_pic);
        R_ClearColor();
        y += CHAR_HEIGHT;
    }
}

static void SCR_DrawDebugPmove(void)
{
    static const char * const types[] = {
        "NORMAL", "SPECTATOR", "DEAD", "GIB", "FREEZE"
    };
    static const char * const flags[] = {
        "DUCKED", "JUMP_HELD", "ON_GROUND",
        "TIME_WATERJUMP", "TIME_LAND", "TIME_TELEPORT",
        "NO_PREDICTION", "TELEPORT_BIT"
    };
    unsigned i, j;
    int x, y;

    if (!scr_showpmove->integer)
        return;

    x = CHAR_WIDTH;
    y = (scr.hud_height - 2 * CHAR_HEIGHT) / 2;

    i = cl.frame.ps.pmove.pm_type;
    if (i > PM_FREEZE)
        i = PM_FREEZE;

    R_DrawString(x, y, 0, MAX_STRING_CHARS, types[i], scr.font_pic);
    y += CHAR_HEIGHT;

    j = cl.frame.ps.pmove.pm_flags;
    for (i = 0; i < 8; i++) {
        if (j & (1 << i)) {
            x = R_DrawString(x, y, 0, MAX_STRING_CHARS, flags[i], scr.font_pic);
            x += CHAR_WIDTH;
        }
    }
}

#endif

//============================================================================

// Sets scr_vrect, the coordinates of the rendered window
void SCR_CalcVrect(void)
{
    scr_vrect.width = scr.hud_width;
    scr_vrect.height = scr.hud_height;
    scr_vrect.x = 0;
    scr_vrect.y = 0;
}

/*
=================
SCR_SizeUp_f

Keybinding command
=================
*/
static void SCR_SizeUp_f(void)
{
	int delta = (scr_viewsize->integer < 100) ? 5 : 10;
    Cvar_SetInteger(scr_viewsize, scr_viewsize->integer + delta, FROM_CONSOLE);
}

/*
=================
SCR_SizeDown_f

Keybinding command
=================
*/
static void SCR_SizeDown_f(void)
{
	int delta = (scr_viewsize->integer <= 100) ? 5 : 10;
	Cvar_SetInteger(scr_viewsize, scr_viewsize->integer - delta, FROM_CONSOLE);
}

/*
=================
SCR_Sky_f

Set a specific sky and rotation speed. If empty sky name is provided, falls
back to server defaults.
=================
*/
static void SCR_Sky_f(void)
{
    char    *name;
    float   rotate;
    vec3_t  axis;
    int     argc = Cmd_Argc();

    if (argc < 2) {
        Com_Printf("Usage: sky <basename> [rotate] [axis x y z]\n");
        return;
    }

    if (cls.state != ca_active) {
        Com_Printf("No map loaded.\n");
        return;
    }

    name = Cmd_Argv(1);
    if (!*name) {
        CL_SetSky();
        return;
    }

    if (argc > 2)
        rotate = atof(Cmd_Argv(2));
    else
        rotate = 0;

    if (argc == 6) {
        axis[0] = atof(Cmd_Argv(3));
        axis[1] = atof(Cmd_Argv(4));
        axis[2] = atof(Cmd_Argv(5));
    } else
        VectorSet(axis, 0, 0, 1);

    R_SetSky(name, rotate, 1, axis);
}

/*
================
SCR_TimeRefresh_f
================
*/
static void SCR_TimeRefresh_f(void)
{
    int     i;
    unsigned    start, stop;
    float       time;

    if (cls.state != ca_active) {
        Com_Printf("No map loaded.\n");
        return;
    }

    start = Sys_Milliseconds();

    if (Cmd_Argc() == 2) {
        // run without page flipping
        R_BeginFrame();
        for (i = 0; i < 128; i++) {
            cl.refdef.viewangles[1] = i / 128.0f * 360.0f;
            R_RenderFrame(&cl.refdef, 0);
        }
        R_EndFrame();
    } else {
        for (i = 0; i < 128; i++) {
            cl.refdef.viewangles[1] = i / 128.0f * 360.0f;

            R_BeginFrame();
            R_RenderFrame(&cl.refdef, 0);
            R_EndFrame();
        }
    }

    stop = Sys_Milliseconds();
    time = (stop - start) * 0.001f;
    Com_Printf("%f seconds (%f fps)\n", time, 128.0f / time);
}


//============================================================================

static void scr_crosshair_changed(cvar_t *self)
{
    char buffer[16];
    int w, h;
    float scale;

    if (scr_crosshair->integer > 0) {
        Q_snprintf(buffer, sizeof(buffer), "ch%i", scr_crosshair->integer);
        scr.crosshair_pic = R_RegisterPic(buffer);
        R_GetPicSize(&w, &h, scr.crosshair_pic);

        // prescale
        scale = Cvar_ClampValue(ch_scale, 0.1f, 9.0f);
        scr.crosshair_width = w * scale;
        scr.crosshair_height = h * scale;
        if (scr.crosshair_width < 1)
            scr.crosshair_width = 1;
        if (scr.crosshair_height < 1)
            scr.crosshair_height = 1;

        if (ch_health->integer) {
            SCR_SetCrosshairColor();
        } else {
            scr.crosshair_color.u8[0] = Cvar_ClampValue(ch_red, 0, 1) * 255;
            scr.crosshair_color.u8[1] = Cvar_ClampValue(ch_green, 0, 1) * 255;
            scr.crosshair_color.u8[2] = Cvar_ClampValue(ch_blue, 0, 1) * 255;
        }
        scr.crosshair_color.u8[3] = Cvar_ClampValue(ch_alpha, 0, 1) * 255;
    } else {
        scr.crosshair_pic = 0;
    }
}

void SCR_SetCrosshairColor(void)
{
    int health;

    if (!ch_health->integer) {
        return;
    }

    health = cl.frame.ps.stats[STAT_HEALTH];
    if (health <= 0) {
        VectorSet(scr.crosshair_color.u8, 0, 0, 0);
        return;
    }

    // red
    scr.crosshair_color.u8[0] = 255;

    // green
    if (health >= 66) {
        scr.crosshair_color.u8[1] = 255;
    } else if (health < 33) {
        scr.crosshair_color.u8[1] = 0;
    } else {
        scr.crosshair_color.u8[1] = (255 * (health - 33)) / 33;
    }

    // blue
    if (health >= 99) {
        scr.crosshair_color.u8[2] = 255;
    } else if (health < 66) {
        scr.crosshair_color.u8[2] = 0;
    } else {
        scr.crosshair_color.u8[2] = (255 * (health - 66)) / 33;
    }
}

void SCR_ModeChanged(void)
{
    IN_Activate();
    Con_CheckResize();
    UI_ModeChanged();
    // video sync flag may have changed
    CL_UpdateFrameTimes();
    cls.disable_screen = 0;
    if (scr.initialized)
        scr.hud_scale = R_ClampScale(scr_scale);

    scr.hud_alpha = 1.f;
}

/*
==================
SCR_RegisterMedia
==================
*/
void SCR_RegisterMedia(void)
{
    int     i, j;

    for (i = 0; i < 2; i++)
        for (j = 0; j < STAT_PICS; j++)
            scr.sb_pics[i][j] = R_RegisterPic(sb_nums[i][j]);

    scr.inven_pic = R_RegisterPic("inventory");
    scr.field_pic = R_RegisterPic("field_3");

    scr.backtile_pic = R_RegisterImage("backtile", IT_PIC, IF_PERMANENT | IF_REPEAT, NULL);

    scr.pause_pic = R_RegisterPic("pause");
    R_GetPicSize(&scr.pause_width, &scr.pause_height, scr.pause_pic);

    scr.loading_pic = R_RegisterPic("loading");
    R_GetPicSize(&scr.loading_width, &scr.loading_height, scr.loading_pic);

    scr.net_pic = R_RegisterPic("net");
    // rerelease art; 0 where there is none, which leaves those two undrawn
    rhud.marker_pic = R_RegisterPic("marker");
    rhud.damage_pic = R_RegisterPic("damage_indicator");
    scr.font_pic = R_RegisterFont(scr_font->string);

    // Quake 1's status bar registers its own again on its next frame, and
    // Quake III's HUD
    SCR_Q1ClearMedia();
    SCR_Q3HudClearMedia();

    scr_crosshair_changed(scr_crosshair);
}

static void scr_font_changed(cvar_t *self)
{
    scr.font_pic = R_RegisterFont(self->string);
}

static void scr_scale_changed(cvar_t *self)
{
    scr.hud_scale = R_ClampScale(self);
}

// the weapon bar itself is further down, next to the inventory screen
static void SCR_WeaponBarInit(void);
static void SCR_WeapNext_f(void);
static void SCR_WeapPrev_f(void);
static void SCR_WeaponWheelDown_f(void);
static void SCR_WeaponWheelUp_f(void);
static void SCR_EquipmentWheelDown_f(void);
static void SCR_EquipmentWheelUp_f(void);

static const cmdreg_t scr_cmds[] = {
    { "timerefresh", SCR_TimeRefresh_f },
    { "sizeup", SCR_SizeUp_f },
    { "sizedown", SCR_SizeDown_f },
    { "sky", SCR_Sky_f },
    { "draw", SCR_Draw_f, SCR_Draw_c },
    { "undraw", SCR_UnDraw_f, SCR_UnDraw_c },
    { "clearchathud", SCR_ClearChatHUD_f },
    { "weapnext", SCR_WeapNext_f },
    { "weapprev", SCR_WeapPrev_f },
    // the rerelease's own names: its default.cfg binds MWHEEL and the d-pad
    // to these, and as unknown commands they went to the game as chat
    { "cl_weapnext", SCR_WeapNext_f },
    { "cl_weapprev", SCR_WeapPrev_f },
    // the rerelease's wheel binds: +wheel the weapons, +wheel2 the equipment
    { "+wheel", SCR_WeaponWheelDown_f },
    { "-wheel", SCR_WeaponWheelUp_f },
    { "+wheel1", SCR_WeaponWheelDown_f },
    { "-wheel1", SCR_WeaponWheelUp_f },
    { "+wheel2", SCR_EquipmentWheelDown_f },
    { "-wheel2", SCR_EquipmentWheelUp_f },
    // the game's: Quake III's "You fragged X" (g_sp.c SP_FragMessage)
    { "q3_frag", SCR_Q3Frag_f },
    { NULL }
};

/*
==================
SCR_Init
==================
*/
void SCR_Init(void)
{
    scr_viewsize = Cvar_Get("viewsize", "100", CVAR_ARCHIVE);
    scr_showpause = Cvar_Get("scr_showpause", "1", 0);
    // [rerelease] 5 s after the last character is typed, from 2.5 s after the
    // message arrived; scr_printspeed is the time per typed character
    scr_centertime = Cvar_Get("scr_centertime", "5", 0);
    scr_printspeed = Cvar_Get("scr_printspeed", "0.04", 0);
    scr_demobar = Cvar_Get("scr_demobar", "1", 0);
    scr_font = Cvar_Get("scr_font", "conchars", 0);
    scr_font->changed = scr_font_changed;
    scr_scale = Cvar_Get("scr_scale", "0", 0);
    scr_scale->changed = scr_scale_changed;
    scr_crosshair = Cvar_Get("crosshair", "0", CVAR_ARCHIVE);
    scr_crosshair->changed = scr_crosshair_changed;

    scr_chathud = Cvar_Get("scr_chathud", "0", 0);
    scr_chathud_lines = Cvar_Get("scr_chathud_lines", "4", 0);
    scr_chathud_time = Cvar_Get("scr_chathud_time", "0", 0);
    scr_chathud_time->changed = cl_timeout_changed;
    scr_chathud_time->changed(scr_chathud_time);
    scr_chathud_x = Cvar_Get("scr_chathud_x", "8", 0);
    scr_chathud_y = Cvar_Get("scr_chathud_y", "-64", 0);

    ch_health = Cvar_Get("ch_health", "0", 0);
    ch_health->changed = scr_crosshair_changed;
    ch_red = Cvar_Get("ch_red", "1", 0);
    ch_red->changed = scr_crosshair_changed;
    ch_green = Cvar_Get("ch_green", "1", 0);
    ch_green->changed = scr_crosshair_changed;
    ch_blue = Cvar_Get("ch_blue", "1", 0);
    ch_blue->changed = scr_crosshair_changed;
    ch_alpha = Cvar_Get("ch_alpha", "1", 0);
    ch_alpha->changed = scr_crosshair_changed;

    ch_scale = Cvar_Get("ch_scale", "1", 0);
    ch_scale->changed = scr_crosshair_changed;
    ch_x = Cvar_Get("ch_x", "0", 0);
    ch_y = Cvar_Get("ch_y", "0", 0);

    scr_draw2d = Cvar_Get("scr_draw2d", "2", 0);
    scr_showturtle = Cvar_Get("scr_showturtle", "1", 0);
    scr_showitemname = Cvar_Get("scr_showitemname", "1", CVAR_ARCHIVE);
    scr_health_bars = Cvar_Get("scr_health_bars", "1", CVAR_ARCHIVE);
    // userinfo too: the game reads it to decide on the key icons, the low
    // ammo warning and the powerup timer, and to send the other two at all
    cl_rerelease_hud = Cvar_Get("cl_rerelease_hud", "1", CVAR_ARCHIVE | CVAR_USERINFO);
    SCR_Q3HudInit();
    cl_weaponbar = Cvar_Get("cl_weaponbar", "1", CVAR_ARCHIVE);
    cl_weaponbar_time = Cvar_Get("cl_weaponbar_time", "0.4", CVAR_ARCHIVE);
    cl_weaponbar_hold = Cvar_Get("cl_weaponbar_hold", "0.8", CVAR_ARCHIVE);
    cl_weaponbar_grace = Cvar_Get("cl_weaponbar_grace", "0.5", CVAR_ARCHIVE);

    // The item wheel.  Off falls back to the scrolling inventory list, which is
    // what the same key has always opened; the menu only offers the switch in
    // the rerelease, where the icon art is complete.
    cl_itemwheel = Cvar_Get("cl_itemwheel", "1", CVAR_ARCHIVE);
    cl_itemwheel_sens = Cvar_Get("cl_itemwheel_sens", "1", CVAR_ARCHIVE);
    // How far the ring's centre sits from the left edge, in screen HEIGHTS -
    // 0.41 is where the rerelease puts it, 0 centres it on the crosshair.
    cl_itemwheel_x = Cvar_Get("cl_itemwheel_x", "0.41", CVAR_ARCHIVE);
    // Bullet time, single player only.  1 leaves the clock alone, for anyone
    // who wants the wheel without the slowdown.
    cl_itemwheel_slowmo = Cvar_Get("cl_itemwheel_slowmo", "0.25", CVAR_ARCHIVE);
    cl_itemwheel_blur = Cvar_Get("cl_itemwheel_blur", "1", CVAR_ARCHIVE);
    SCR_WeaponBarInit();
    scr_lag_x = Cvar_Get("scr_lag_x", "-1", 0);
    scr_lag_y = Cvar_Get("scr_lag_y", "-1", 0);
    scr_lag_draw = Cvar_Get("scr_lag_draw", "0", 0);
    scr_lag_min = Cvar_Get("scr_lag_min", "0", 0);
    scr_lag_max = Cvar_Get("scr_lag_max", "200", 0);
	scr_alpha = Cvar_Get("scr_alpha", "1", 0);
	scr_fps = Cvar_Get("scr_fps", "0", CVAR_ARCHIVE);
#ifdef USE_DEBUG
    scr_showstats = Cvar_Get("scr_showstats", "0", 0);
    scr_showpmove = Cvar_Get("scr_showpmove", "0", 0);
#endif

    Cmd_Register(scr_cmds);

    scr_scale_changed(scr_scale);

    scr.initialized = true;
}

void SCR_Shutdown(void)
{
    Cmd_Deregister(scr_cmds);
    scr.initialized = false;
}

/*
================
SCR_BeginLoadingPlaque
================
*/
void SCR_BeginLoadingPlaque(void)
{
    if (!cls.state) {
        return;
    }

    if (cls.disable_screen) {
        return;
    }

#if USE_DEBUG
    if (developer->integer) {
        return;
    }
#endif

    // if at console or menu, don't bring up the plaque
    if (cls.key_dest & (KEY_CONSOLE | KEY_MENU)) {
        return;
    }

    scr.draw_loading = true;
    SCR_UpdateScreen();

    cls.disable_screen = Sys_Milliseconds();
}

/*
================
SCR_EndLoadingPlaque
================
*/
void SCR_EndLoadingPlaque(void)
{
    if (!cls.state) {
        return;
    }
    cls.disable_screen = 0;
    Con_ClearNotify_f();
}

// Clear any parts of the tiled background that were drawn on last frame
static void SCR_TileClear(void)
{
}

/*
===============================================================================

STAT PROGRAMS

===============================================================================
*/

#define ICON_WIDTH  24
#define ICON_HEIGHT 24
#define DIGIT_WIDTH 16
#define ICON_SPACE  8

#define HUD_DrawString(x, y, string) \
    R_DrawString(x, y, 0, MAX_STRING_CHARS, string, scr.font_pic)

#define HUD_DrawAltString(x, y, string) \
    R_DrawString(x, y, UI_XORCOLOR, MAX_STRING_CHARS, string, scr.font_pic)

#define HUD_DrawCenterString(x, y, string) \
    SCR_DrawStringMulti(x, y, UI_CENTER, MAX_STRING_CHARS, string, scr.font_pic)

#define HUD_DrawAltCenterString(x, y, string) \
    SCR_DrawStringMulti(x, y, UI_CENTER | UI_XORCOLOR, MAX_STRING_CHARS, string, scr.font_pic)

static void HUD_DrawNumber(int x, int y, int color, int width, int value)
{
    char    num[16], *ptr;
    int     l;
    int     frame;

    if (width < 1)
        return;

    // draw number string
    if (width > 5)
        width = 5;

    color &= 1;

    l = Q_scnprintf(num, sizeof(num), "%i", value);
    if (l > width)
        l = width;
    x += 2 + DIGIT_WIDTH * (width - l);

    ptr = num;
    while (*ptr && l) {
        if (*ptr == '-')
            frame = STAT_MINUS;
        else
            frame = *ptr - '0';

        R_DrawPic(x, y, scr.sb_pics[color][frame]);
        x += DIGIT_WIDTH;
        ptr++;
        l--;
    }
}

/*
===============================================================================

WEAPON BAR

The rerelease's weapon bar.  The mouse wheel slides a highlight along the guns
you are carrying WITHOUT switching, and the one you land on is raised a moment
after you stop scrolling - so you can run the whole list without cycling
through every weapon on the way.

It lives entirely on the client, because the highlight has to follow the wheel
with no server round trip, and everything it needs is already on this side:
the counts arrive as svc_inventory, the item names as CS_ITEMS, and the gun in
your hands is ps.gunindex.  The switch itself is an ordinary "use <item>" sent
once the selection settles.

The slot order below is the rerelease's item_id_t order (src/rerelease/
g_local.h), which is what its bar is sorted by, and it is used ONLY in the
rerelease game - where g_items.c's rerelease_weapon_order[] walks the same
sequence, so the bar and a plain weapnext agree.  Every other game keeps this
tree's own itemlist order, wb_classic_order[] below, and the 1997 backwards
weapnext with it: the bar must never reorder the original game's weapon cycle.

A weapon this game does not have simply never resolves and is skipped.

===============================================================================
*/

typedef struct {
    const char  *item;      // CS_ITEMS pickup name
    const char  *icon;      // pic name, minus the extension
    const char  *view;      // CS_MODELS path, which is how ps.gunindex names it
    const char  *ammo;      // CS_ITEMS pickup name of its ammo, NULL for none
    int         set;        // WB_Q2, or Quake III's or Quake's gun (WB_NUM_Q3/Q1_SLOTS)
    const char  *ammo_icon; // its ammo's pic, when iw_icons[] has none for it
} wbslot_t;

enum { WB_Q2, WB_Q3, WB_Q1, WB_TA };

static const wbslot_t wb_slots[] = {
    { "Blaster",          "w_blaster",       "models/weapons/v_blast/tris.md2",     NULL },
    { "Chainfist",        "w_chainfist",     "models/weapons/v_chainf/tris.md2",    NULL },
    { "Shotgun",          "w_shotgun",       "models/weapons/v_shotg/tris.md2",     "Shells" },
    { "Super Shotgun",    "w_sshotgun",      "models/weapons/v_shotg2/tris.md2",    "Shells" },
    { "Machinegun",       "w_machinegun",    "models/weapons/v_machn/tris.md2",     "Bullets" },
    { "ETF Rifle",        "w_etf_rifle",     "models/weapons/v_etf_rifle/tris.md2", "Flechettes" },
    { "Chaingun",         "w_chaingun",      "models/weapons/v_chain/tris.md2",     "Bullets" },
    { "Grenades",         "a_grenades",      "models/weapons/v_handgr/tris.md2",    "Grenades" },
    { "Trap",             "a_trap",          "models/weapons/v_trap/tris.md2",      "Trap" },
    { "Tesla",            "a_tesla",         "models/weapons/v_tesla/tris.md2",     "Tesla" },
    { "Grenade Launcher", "w_glauncher",     "models/weapons/v_launch/tris.md2",    "Grenades" },
    // no flare gun: it is not on the rerelease's bar, and its "w_flareg" icon
    // was never authored anywhere.  It is still an item, so "use Flare Gun"
    // and the inventory screen still reach it.
    { "Prox Launcher",    "w_proxlaunch",    "models/weapons/v_plaunch/tris.md2",   "Prox" },
    { "Rocket Launcher",  "w_rlauncher",     "models/weapons/v_rocket/tris.md2",    "Rockets" },
    { "HyperBlaster",     "w_hyperblaster",  "models/weapons/v_hyperb/tris.md2",    "Cells" },
    { "Ionripper",        "w_ripper",        "models/weapons/v_boomer/tris.md2",    "Cells" },
    { "Plasma Beam",      "w_heatbeam",      "models/weapons/v_beamer/tris.md2",    "Cells" },
    { "Railgun",          "w_railgun",       "models/weapons/v_rail/tris.md2",      "Slugs" },
    { "Phalanx",          "w_phallanx",      "models/weapons/v_shotx/tris.md2",     "Mag Slug" },
    { "BFG10K",           "w_bfg",           "models/weapons/v_bfg/tris.md2",       "Cells" },
    { "Disruptor",        "w_disintegrator", "models/weapons/v_dist/tris.md2",      "Rounds" },

    /* QUAKE III'S GUNS - the bot match's g_q3_weapons (baseq2 g_q3weap.c), in
       Quake III's own weapon order, with its own HUD icons (baseq3 pak0,
       32x32). Matt, 2026-11-18: "show the weapon wheel UI from the rerelease
       with q3 weapon load out". The game lists them after every Quake II item
       (g_items.c), and six share a Quake II gun's pickup name, so a Q3 slot is
       the LAST item of its name (SCR_WeaponBarFindItem). "use <name>" gets the
       player's own game's gun either way (Q3W_FindItem). They are looked at
       only while the server runs Quake III's guns (cl.q3_weapons). */
    { "Gauntlet",         "/icons/iconw_gauntlet.tga",   "models/weapons2/gauntlet/gauntlet.md3",   NULL,        WB_Q3 },
    { "Machinegun",       "/icons/iconw_machinegun.tga", "models/weapons2/machinegun/machinegun.md3", "Bullets", WB_Q3, "/icons/icona_machinegun.tga" },
    { "Shotgun",          "/icons/iconw_shotgun.tga",    "models/weapons2/shotgun/shotgun.md3",     "Shells",    WB_Q3, "/icons/icona_shotgun.tga" },
    { "Grenade Launcher", "/icons/iconw_grenade.tga",    "models/weapons2/grenadel/grenadel.md3",   "Grenades",  WB_Q3, "/icons/icona_grenade.tga" },
    { "Rocket Launcher",  "/icons/iconw_rocket.tga",     "models/weapons2/rocketl/rocketl.md3",     "Rockets",   WB_Q3, "/icons/icona_rocket.tga" },
    { "Lightning Gun",    "/icons/iconw_lightning.tga",  "models/weapons2/lightning/lightning.md3", "Lightning", WB_Q3, "/icons/icona_lightning.tga" },
    { "Railgun",          "/icons/iconw_railgun.tga",    "models/weapons2/railgun/railgun.md3",     "Slugs",     WB_Q3, "/icons/icona_railgun.tga" },
    { "Plasma Gun",       "/icons/iconw_plasma.tga",     "models/weapons2/plasma/plasma.md3",       "Cells",     WB_Q3, "/icons/icona_plasma.tga" },
    { "BFG10K",           "/icons/iconw_bfg.tga",        "models/weapons2/bfg/bfg.md3",             "Bfg Ammo",  WB_Q3, "/icons/icona_bfg.tga" },
    // g_q3_grapple's hook: its item comes after Quake's (SCR_WeaponBarFindItem)
    { "Grappling Hook",   "/icons/iconw_grapple.tga",    "models/weapons2/grapple/grapple.md3",     NULL,        WB_Q3 },

    /* TEAM ARENA'S GUNS (g_q3weap.c, placed by its maps - g_ta.c), after the
       hook as Team Arena numbers them (WP_NAILGUN 11, PROX_LAUNCHER 12,
       CHAINGUN 13). Matt, 2026-11-27: "The new team arena weapons don't show up
       on the weapon select wheels" - they had no slot. Their items are the last
       of all (g_items.c), and every name is taken already - Quake II's Chaingun
       and Prox Launcher, Quake's Nailgun - so a Team Arena slot is the last item
       of its name after the Grappling Hook (SCR_WeaponBarFindItem). The icons
       are the images Team Arena's own icons/iconw_* and icona_* shaders draw
       (missionpack pak0 scripts/gfx.shader); no missionpack, no icon, no slot.
       Only while the server runs Quake III's guns, like the slots above. */
    { "Nailgun",          "/icons/nailgun128.tga",       "models/weapons/nailgun/nailgun.md3",      "Nails",           WB_TA, "/icons/ammo_nailgun.tga" },
    { "Prox Launcher",    "/icons/proxmine.tga",         "models/weapons/proxmine/proxmine.md3",    "Proximity Mines", WB_TA, "/icons/ammo_proxmine.tga" },
    { "Chaingun",         "/icons/chaingun128.tga",      "models/weapons/vulcan/vulcan.md3",        "Chaingun Belt",   WB_TA, "/icons/ammo_chaingun.tga" },

    /* QUAKE'S GUNS - the bot match's g_q3_weapons 3 (baseq2 g_q1weap.c), in
       Quake's order, with its status bar's weapon and ammo icons (gfx.wad).
       Their items come after Quake III's, and four share a name with a Quake II
       or Quake III gun, so a Quake slot is the last item of its name and a
       Quake III slot the last one before Quake's "Axe" (SCR_WeaponBarResolve).
       Nails are Quake II's bullets. Looked at only while the server runs
       Quake's guns (cl.q1_weapons). */
    { "Axe",              "/id1/id1/gfx/weapons/ww_axe_1.lmp",      "id1/id1/progs/v_axe.mdl",   NULL,      WB_Q1 },
    { "Shotgun",          "/id1/id1/gfx/weapons/ww_shotgun1_1.lmp", "id1/id1/progs/v_shot.mdl",  "Shells",  WB_Q1, "/id1/id1/gfx/sb_shells.lmp" },
    { "Super Shotgun",    "/id1/id1/gfx/weapons/ww_shotgun2_1.lmp", "id1/id1/progs/v_shot2.mdl", "Shells",  WB_Q1, "/id1/id1/gfx/sb_shells.lmp" },
    { "Nailgun",          "/id1/id1/gfx/weapons/ww_nail1_1.lmp",    "id1/id1/progs/v_nail.mdl",  "Bullets", WB_Q1, "/id1/id1/gfx/sb_nails.lmp" },
    { "Super Nailgun",    "/id1/id1/gfx/weapons/ww_nail2_1.lmp",    "id1/id1/progs/v_nail2.mdl", "Bullets", WB_Q1, "/id1/id1/gfx/sb_nails.lmp" },
    { "Grenade Launcher", "/id1/id1/gfx/weapons/ww_rocket1_1.lmp",  "id1/id1/progs/v_rock.mdl",  "Rockets", WB_Q1, "/id1/id1/gfx/sb_rocket.lmp" },
    { "Rocket Launcher",  "/id1/id1/gfx/weapons/ww_rocket2_1.lmp",  "id1/id1/progs/v_rock2.mdl", "Rockets", WB_Q1, "/id1/id1/gfx/sb_rocket.lmp" },
    { "Thunderbolt",      "/id1/id1/gfx/weapons/ww_light_1.lmp",    "id1/id1/progs/v_light.mdl", "Cells",   WB_Q1, "/id1/id1/gfx/sb_cells.lmp" },
};

// the Quake III slots (Team Arena's three among them), then Quake's, at the
// end of wb_slots[]
#define WB_NUM_Q3_SLOTS     13
#define WB_NUM_Q1_SLOTS     8

// The same weapons in this tree's own itemlist order, which is the order a
// weapnext walks outside the rerelease game.  Listed by pickup name so it can
// only ever name a weapon wb_slots[] also has.  Quake II's only: Quake III's
// keep their own order after them.
static const char *const wb_classic_order[] = {
    "Blaster", "Shotgun", "Super Shotgun", "Machinegun", "Chaingun",
    "Grenades", "Grenade Launcher", "Rocket Launcher", "HyperBlaster",
    "Railgun", "BFG10K", "Trap", "Disruptor", "Tesla", "Prox Launcher",
    "ETF Rifle", "Plasma Beam", "Chainfist", "Ionripper", "Phalanx",
};

#define WB_NUM_SLOTS    ((int)q_countof(wb_slots))

#define WB_NUM_Q2_SLOTS (WB_NUM_SLOTS - WB_NUM_Q3_SLOTS - WB_NUM_Q1_SLOTS)

// the two lists have to hold the same Quake II weapons
typedef char wb_orders_agree[q_countof(wb_classic_order) == WB_NUM_Q2_SLOTS ? 1 : -1];

// the w_* pics are 24x24; the bar draws them a little larger, the way the
// rerelease sits its own row over the status bar
#define WB_ICON_SIZE    32

static struct {
    int         item[WB_NUM_SLOTS];     // CS_ITEMS index, -1 if this game has no such item
    int         ammo[WB_NUM_SLOTS];     // CS_ITEMS index of its ammo, -1 for none
    qhandle_t   pic[WB_NUM_SLOTS];
    int         order[WB_NUM_SLOTS];    // wb_slots[] indices, in cycle order
    int         place[WB_NUM_SLOTS];    // wb_slots[] index -> where it sits in order[]
    int         dir;                    // which way along order[] weapnext runs
    int         selected;               // slot the highlight is on, -1 when idle
    unsigned    input_time;             // cls.realtime of the last wheel step
    bool        committed;              // the "use" has already gone out
    int         commit_slot;            // slot the "use" named, -1 if none yet
    int         last_slot;              // where the highlight was when the bar went idle
    unsigned    idle_time;              // cls.realtime the bar went idle
} wb;

// The item a slot of (set) names. The game lists Quake II's items, then Quake
// III's guns, then Quake's (g_items.c), and a name can be in all three: Quake's
// is the last item of the name, Quake III's the last one before Quake's first
// gun, the Axe - a name only Quake has - and Quake II's the first.
static int SCR_WeaponBarFindItem(const char *name, int set)
{
    int     i;

    if (!name)
        return -1;

    if (set != WB_Q2) {
        int begin = 0, end = MAX_ITEMS;
        // Quake's guns end at the Grappling Hook (a name only it has), and Team
        // Arena's start after it: Team Arena's Nailgun is the last of that name
        // since it came in, and a Quake slot reaching it lost Quake's nailgun
        int hook = SCR_WeaponBarFindItem("Grappling Hook", WB_Q2);
        if (set == WB_Q3) {
            int axe = SCR_WeaponBarFindItem("Axe", WB_Q2);
            if (axe >= 0)
                end = axe;
        } else if (set == WB_Q1) {
            if (hook >= 0)
                end = hook;
        } else if (set == WB_TA) {
            if (hook < 0)
                return -1;
            begin = hook + 1;
        }
        for (i = end - 1; i >= begin; i--)
            if (!strcmp(cl.configstrings[CS_ITEMS + i], name))
                return i;
        // a Quake III item listed after Quake's (the grappling hook): its
        // name is its own
        if (set == WB_Q3 && end < MAX_ITEMS)
            for (i = MAX_ITEMS - 1; i >= end; i--)
                if (!strcmp(cl.configstrings[CS_ITEMS + i], name))
                    return i;
        return -1;
    }

    for (i = 0; i < MAX_ITEMS; i++)
        if (!strcmp(cl.configstrings[CS_ITEMS + i], name))
            return i;

    return -1;
}

// Resolved fresh every time the bar wakes up rather than cached against the
// map load, so it can never be left pointing at the previous level's item
// numbering.  Twenty-odd names against 256 configstrings, once per scroll.
static void SCR_WeaponBarResolve(void)
{
    int     i, j;

    for (i = 0; i < WB_NUM_SLOTS; i++) {
        wb.order[i] = i;

        // Quake III's or Quake's guns only while the server deals them:
        // otherwise their items exist but nobody carries one, and their icons
        // are not looked up (a missing pic is a file search every time)
        if (((wb_slots[i].set == WB_Q3 || wb_slots[i].set == WB_TA) && !cl.q3_weapons) ||
            (wb_slots[i].set == WB_Q1 && !cl.q1_weapons)) {
            wb.item[i] = wb.ammo[i] = -1;
            wb.pic[i] = 0;
            continue;
        }

        wb.item[i] = SCR_WeaponBarFindItem(wb_slots[i].item, wb_slots[i].set);
        wb.ammo[i] = SCR_WeaponBarFindItem(wb_slots[i].ammo, WB_Q2);
        wb.pic[i] = wb.item[i] >= 0 ? R_RegisterPic2(wb_slots[i].icon) : 0;

        // No icon, no slot.  baseq2 carries none of the rogue or xatrix art,
        // so a cheated-in Disruptor there would otherwise sit on the bar as an
        // empty cell with an ammo count floating over it.  Dropping the item
        // index takes the slot out of the draw, the step and the seed at once;
        // the weapon is still an item, so "use" and the inventory reach it.
        if (!wb.pic[i])
            wb.item[i] = -1;
    }

    // The rerelease sorts its bar by item_id_t and runs weapnext FORWARD along
    // it; the 1997 game walks its item list backwards, so "next" moves toward
    // the blaster.  Match whichever game we are connected to - this is the
    // same test M_RereleaseGame() makes on the other side.
    if (!Q_stricmp(cl.gamedir, "rerelease")) {
        wb.dir = 1;
    } else {
        wb.dir = -1;
        for (i = 0; i < WB_NUM_Q2_SLOTS; i++)
            for (j = 0; j < WB_NUM_Q2_SLOTS; j++)
                if (!strcmp(wb_slots[j].item, wb_classic_order[i])) {
                    wb.order[i] = j;
                    break;
                }
        // Quake III's and Quake's stay where they are, after them
    }

    for (i = 0; i < WB_NUM_SLOTS; i++)
        wb.place[wb.order[i]] = i;
}

// The gun in our hands, named by its view model.  No stat needed: the server
// already tells us which model the player state is holding, and the view model
// is unique per weapon.
static int SCR_WeaponBarHeld(void)
{
    const char  *model;
    int         i;

    if (cl.frame.ps.gunindex <= 0 || cl.frame.ps.gunindex >= MAX_MODELS)
        return -1;

    model = cl.configstrings[CS_MODEL(cl.frame.ps.gunindex)];
    for (i = 0; i < WB_NUM_SLOTS; i++)
        if (!strcmp(model, wb_slots[i].view))
            return i;

    return -1;
}

static bool SCR_WeaponBarCarried(int slot)
{
    return wb.item[slot] >= 0 && cl.inventory[wb.item[slot]] > 0;
}

// Returns false when the bar cannot take the input - not in a game, dead, or
// holding something it does not know about - so the caller can hand the
// command to the server instead.
static bool SCR_WeaponBarStep(int dir)
{
    int     i, from;

    if (cls.state != ca_active || cls.demo.playback)
        return false;
    if (cl.frame.ps.stats[STAT_HEALTH] <= 0)
        return false;

    // A step while the bar is still up - through the settle AND the whole
    // fade - continues from the highlight the player can see, even once the
    // "use" for it has gone out.  Re-seeding from the weapon in our hands
    // there is what made a late correction jump: the switch costs a server
    // round trip plus the lowering animation, so ps.gunindex still names the
    // weapon you scrolled away from for long after the commit, and the
    // highlight would snap back to it.
    if (wb.selected < 0) {
        unsigned    grace = Cvar_ClampValue(cl_weaponbar_grace, 0, 5) * 1000;

        SCR_WeaponBarResolve();

        // Just missed it: for a moment after the bar has faded out a step
        // picks the selection back up where it left off rather than starting
        // over from the gun, so a correction that comes in a touch late still
        // lands where the player was aiming it.  A resume keeps commit_slot,
        // so settling back on the weapon already on its way to us does not
        // ask for it a second time.
        if (wb.last_slot >= 0 && SCR_WeaponBarCarried(wb.last_slot) &&
            cls.realtime - wb.idle_time <= grace) {
            wb.selected = wb.last_slot;
        } else {
            wb.selected = SCR_WeaponBarHeld();
            wb.commit_slot = -1;
        }

        // nothing the bar can highlight - leave it idle rather than selected
        // on a weapon it has no name or icon for.  The same when the gun in our
        // hands is not in the inventory: the inventory has not arrived yet
        // (it is empty after a load until the server sends it), and taking the
        // step anyway swallowed it with nothing to move to - hand it to the
        // server's weapnext instead.
        if (wb.selected < 0 || wb.item[wb.selected] < 0 || !SCR_WeaponBarCarried(wb.selected)) {
            wb.selected = -1;
            return false;
        }
    }

    // Back out of the committed state: a correction during the fade then
    // settles and sends like any other selection, and the refreshed
    // input_time below takes the bar back to full opacity, which is what
    // shows the player the late input was taken.
    wb.committed = false;

    dir *= wb.dir;
    from = wb.place[wb.selected];
    for (i = 1; i <= WB_NUM_SLOTS; i++) {
        int next = wb.order[((from + dir * i) % WB_NUM_SLOTS + WB_NUM_SLOTS) % WB_NUM_SLOTS];
        if (SCR_WeaponBarCarried(next)) {
            wb.selected = next;
            break;
        }
    }

    wb.input_time = cls.realtime;
    return true;
}

// Raise the highlighted weapon once the wheel has been still long enough, then
// leave the bar up a moment more so you can see what you landed on.
static void SCR_WeaponBarThink(void)
{
    unsigned    settle, hold;
    int         target;

    if (wb.selected < 0)
        return;

    if (cls.state != ca_active) {
        wb.selected = -1;
        wb.last_slot = -1;
        wb.commit_slot = -1;
        return;
    }

    settle = cl_weaponbar_time->value * 1000;
    hold = cl_weaponbar_hold->value * 1000;

    if (!wb.committed && cls.realtime - wb.input_time >= settle) {
        wb.committed = true;

        // What we are on our way to holding, which is not the same thing as
        // what we are holding: once a "use" has gone out the gun in our hands
        // takes a round trip plus the lowering animation to catch up.  Test
        // the correction against the request, so that scrolling back onto the
        // weapon we started from still cancels a switch that is in flight,
        // and so that landing again on the one already coming does not ask
        // for it twice.
        target = wb.commit_slot >= 0 ? wb.commit_slot : SCR_WeaponBarHeld();

        if (wb.selected != target)
            CL_ClientCommand(va("use %s", wb_slots[wb.selected].item));
        wb.commit_slot = wb.selected;
    }

    // keep the place across the fade-out, for the grace window in Step()
    if (cls.realtime - wb.input_time >= settle + hold) {
        wb.last_slot = wb.selected;
        wb.idle_time = cls.realtime;
        wb.selected = -1;
    }
}

// The HUD digit pics at an arbitrary size.  Shared: the weapon bar sits them
// above an icon three abreast, the item wheel under one.
static void SCR_DrawHudDigits(int cx, int y, int color, int value, int dw, int dh)
{
    char    num[8];
    int     i, l, x;

    l = Q_scnprintf(num, sizeof(num), "%i", value);
    if (l > 4)
        l = 4;

    x = cx - l * dw / 2;
    for (i = 0; i < l; i++) {
        R_DrawStretchPic(x, y, dw, dh, scr.sb_pics[color][num[i] - '0']);
        x += dw;
    }
}

static void SCR_WeaponBarOutline(int x, int y, int w, int h, uint32_t color)
{
    R_DrawFill32(x, y, w, 1, color);
    R_DrawFill32(x, y + h - 1, w, 1, color);
    R_DrawFill32(x, y + 1, 1, h - 2, color);
    R_DrawFill32(x + w - 1, y + 1, 1, h - 2, color);
}

static void SCR_DrawWeaponBar(void)
{
    int         list[WB_NUM_SLOTS];
    int         i, count, slot_w, icon_sz, digit_w, digit_h, x, icon_y, name_y;
    unsigned    settle, elapsed;
    float       alpha, base;

    if (wb.selected < 0)
        return;

    count = 0;
    for (i = 0; i < WB_NUM_SLOTS; i++)
        if (SCR_WeaponBarCarried(wb.order[i]))
            list[count++] = wb.order[i];
    if (!count)
        return;

    // fade out over the hold, once the weapon has actually been raised
    settle = cl_weaponbar_time->value * 1000;
    elapsed = cls.realtime - wb.input_time;
    alpha = 1.0f;
    if (elapsed > settle) {
        unsigned hold = cl_weaponbar_hold->value * 1000;
        if (hold)
            alpha = 1.0f - (float)(elapsed - settle) / hold;
    }
    alpha = max(0.0f, min(1.0f, alpha));
    if (alpha <= 0.0f)
        return;

    base = Cvar_ClampValue(scr_alpha, 0, 1);
    R_SetAlpha(alpha * base);

    // the icon sets the pitch and the count is scaled to fit three digits
    // across it; with every weapon carried the row still has to cross the HUD,
    // so give up icon size before it runs off the edge
    slot_w = WB_ICON_SIZE + 8;
    if (count * slot_w > scr.hud_width - 16)
        slot_w = (scr.hud_width - 16) / count;
    icon_sz = min(WB_ICON_SIZE, slot_w - 4);
    icon_sz = max(icon_sz, 8);
    digit_w = max(icon_sz * 5 / 16, 4);
    digit_h = max(icon_sz * 9 / 16, 6);

    icon_y = scr.hud_height - 84;
    // over Quake III's taller status bar (hud_q3.c), with room for its head
    if (scr_q3_bar_top)
        icon_y = min(icon_y, scr_q3_bar_top - icon_sz - 8);
    name_y = icon_y - digit_h - CHAR_HEIGHT - 6;
    x = (scr.hud_width - count * slot_w) / 2;

    HUD_DrawCenterString(scr.hud_width / 2, name_y,
                         cl.configstrings[CS_ITEMS + wb.item[wb.selected]]);

    for (i = 0; i < count; i++, x += slot_w) {
        int slot = list[i];
        int cx = x + slot_w / 2;
        int ammo = wb.ammo[slot] >= 0 ? cl.inventory[wb.ammo[slot]] : -1;

        if (slot == wb.selected)
            SCR_WeaponBarOutline(cx - slot_w / 2, icon_y - 2, slot_w, icon_sz + 4,
                                 MakeColor(255, 255, 0, (int)(alpha * 255)));

        if (ammo >= 0)
            SCR_DrawHudDigits(cx, icon_y - digit_h - 2, ammo ? 0 : 1, ammo,
                                digit_w, digit_h);

        if (!ammo)
            R_SetAlpha(alpha * 0.5f * base);

        R_DrawStretchPic(cx - icon_sz / 2, icon_y, icon_sz, icon_sz, wb.pic[slot]);

        if (!ammo)
            R_SetAlpha(alpha * base);
    }

    R_SetAlpha(base);
}

static void SCR_WeaponBarInit(void)
{
    wb.selected = -1;
    wb.last_slot = -1;
    wb.commit_slot = -1;
}

static void SCR_WeaponBarCmd(int dir)
{
    if (cl_weaponbar->integer && SCR_WeaponBarStep(dir))
        return;

    // the bar cannot take it - let the game cycle weapons the old way
    if (!CL_ForwardToServer())
        Com_Printf("Can't \"%s\", not connected\n", Cmd_Argv(0));
}

// Forward along the bar, which is the way the rerelease runs it.  The 1997
// game walks its item list backwards for weapnext; matching that here would
// send the highlight left when the wheel says next.
static void SCR_WeapNext_f(void)
{
    SCR_WeaponBarCmd(1);
}

static void SCR_WeapPrev_f(void)
{
    SCR_WeaponBarCmd(-1);
}

/*
===============================================================================

ITEM WHEEL

The rerelease's hold-to-open item wheel, on the key that already opens the
inventory.  Hold it and everything you are carrying is laid out around a ring
with the mouse steering a cursor inside it; let go and whatever the cursor
landed on is used.

NOTHING IS SELECTED UNTIL THE CURSOR IS OUT ON THE BAND.  The hub is the empty
choice - the cursor starts there, and bringing it back there clears the
selection again - so a release is only ever a request when the player pointed
at something.  Tapping the key, or opening the wheel and thinking better of it,
uses nothing at all.  An item is not armed just for being the only one you have.

WHAT GOES ON THE RING IS WHAT THE PLAYER CAN ACTUALLY SELECT: the powerups and
the two power armours, and nothing else.  Ammo, armour, keys and the rest of
what the inventory carries are readouts - the server answers a "use" for one of
them with "Item is not usable" - so a ring slot for them is a slot the cursor
can land on and do nothing.  Weapons are off it too: this tree already puts them
on the weapon bar above, on the mouse wheel, which is the rerelease's split as
well.  The ammo a selection consumes is not lost, it just moves to the middle,
where the hub shows the count for the thing the highlighted item burns.

It is a REPLACEMENT for the scrolling inventory list, not an addition: with
cl_itemwheel off - or in any game but the rerelease, which is the only one whose
art has an icon for every item - the same key opens the list it always did.

THE SAME RING IS ALSO THE WEAPON WHEEL.  The rerelease binds +wheel to its
weapon wheel and +wheel2 to this one (its default.cfg; "%bind:+wheel2" in its
hints).  Held open on +wheel it lays out the weapons you carry, in the weapon
bar's order and with the bar's icons, each with its ammo count under it, and a
release raises the one you pointed at.  Everything else - the hub, the cursor,
the blur, the slowdown - is shared, and only one of the two is up at a time.

Like the weapon bar above, this lives entirely on the client.  The server is
still told to open the inventory, because that is what makes it send the counts
(svc_inventory is only ever emitted in answer to "inven"), but the ring, the
cursor and the selection are all local: a wheel that had to ask the server which
way the mouse moved would be useless.

Three things happen to the rest of the game while it is up, all of them driven
off SCR_ItemWheelPhase() so they come and go with the same fade as the ring:

  - the world behind it blurs, through the same bloom path the menu uses
    (vkpt_bloom_update), so the ring reads against a busy scene;
  - in SINGLE PLAYER time slows to cl_itemwheel_slowmo - CL_GetTimeScale(),
    applied in Com_Frame - which is the rerelease's bullet time.  Not in
    multiplayer, where one player's inventory key must not slow the server;
  - the sound pitches down with it, or the slowdown sounds like the game has
    hitched rather than like time has thickened.

The mouse is taken off the view for the duration and put on the cursor, which
is clamped inside the ring and cannot leave it.  Movement keys are deliberately
left alone: you can still back out of a room while you pick.

===============================================================================
*/

// The item icons, by the CS_ITEMS name the server publishes.  Same arrangement
// as wb_slots[] above and for the same reason: the icon a gitem_t carries is
// known only to the game library, and nothing in the protocol ever tells the
// client about it.  Taken from itemlist[] in src/baseq2/g_items.c - if an item
// is added there, add it here or it reaches the wheel without a picture.
//
// "wheel" is every itemlist[] entry that has a use function and is not a weapon
// - eighteen of them, which is the ring in the screenshot this was built from.
// The rest keep their row because the table is also what the hub looks the ammo
// icon up in, and because it is easier to check against itemlist[] when it
// mirrors it whole.
//
// "ammo" is what USING the item spends, which is not the same as the gitem_t
// ammo field: the power armours have none, and drain cells from inside
// Power_Armor() in g_combat.c instead.  Only the ring entries need it - it is
// what the hub puts its count under.
typedef struct {
    const char  *item;      // CS_ITEMS pickup name
    const char  *icon;      // pic name, minus the extension
    const char  *ammo;      // CS_ITEMS name of what it burns, NULL for none
    bool        wheel;      // belongs on the ring
} iwicon_t;

static const iwicon_t iw_icons[] = {
    { "Body Armor",          "i_bodyarmor",       NULL,      false },
    { "Combat Armor",        "i_combatarmor",     NULL,      false },
    { "Jacket Armor",        "i_jacketarmor",     NULL,      false },
    { "Armor Shard",         "i_jacketarmor",     NULL,      false },
    { "Power Screen",        "i_powerscreen",     "Cells",   true  },
    { "Power Shield",        "i_powershield",     "Cells",   true  },
    { "Blaster",             "w_blaster",         NULL,      false },
    { "Shotgun",             "w_shotgun",         NULL,      false },
    { "Super Shotgun",       "w_sshotgun",        NULL,      false },
    { "Machinegun",          "w_machinegun",      NULL,      false },
    { "Chaingun",            "w_chaingun",        NULL,      false },
    { "Grenades",            "a_grenades",        NULL,      false },
    { "Grenade Launcher",    "w_glauncher",       NULL,      false },
    { "Rocket Launcher",     "w_rlauncher",       NULL,      false },
    { "HyperBlaster",        "w_hyperblaster",    NULL,      false },
    { "Railgun",             "w_railgun",         NULL,      false },
    { "BFG10K",              "w_bfg",             NULL,      false },
    { "Flare Gun",           "w_flareg",          NULL,      false },
    { "Shells",              "a_shells",          NULL,      false },
    { "Bullets",             "a_bullets",         NULL,      false },
    { "Cells",               "a_cells",           NULL,      false },
    { "Rockets",             "a_rockets",         NULL,      false },
    { "Slugs",               "a_slugs",           NULL,      false },
    { "Quad Damage",         "p_quad",            NULL,      true  },
    { "Invulnerability",     "p_invulnerability", NULL,      true  },
    { "Flashlight",          "p_torch",           NULL,      true  },
    { "Silencer",            "p_silencer",        NULL,      true  },
    { "Rebreather",          "p_rebreather",      NULL,      true  },
    { "Environment Suit",    "p_envirosuit",      NULL,      true  },
    { "Ancient Head",        "i_fixme",           NULL,      false },
    { "Adrenaline",          "p_adrenaline",      NULL,      false },
    { "Bandolier",           "p_bandolier",       NULL,      false },
    { "Ammo Pack",           "i_pack",            NULL,      false },
    { "Data CD",             "k_datacd",          NULL,      false },
    { "Power Cube",          "k_powercube",       NULL,      false },
    { "Pyramid Key",         "k_pyramid",         NULL,      false },
    { "Data Spinner",        "k_dataspin",        NULL,      false },
    { "Security Pass",       "k_security",        NULL,      false },
    { "Blue Key",            "k_bluekey",         NULL,      false },
    { "Red Key",             "k_redkey",          NULL,      false },
    { "Commander's Head",    "k_comhead",         NULL,      false },
    { "Airstrike Marker",    "i_airstrike",       NULL,      false },
    { "Yellow Key",          "n64/i_yellow_key",  NULL,      false },
    { "Trap",                "a_trap",            NULL,      false },
    { "Disruptor",           "w_disintegrator",   NULL,      false },
    { "Rounds",              "a_disruptor",       NULL,      false },
    { "Tesla",               "a_tesla",           NULL,      false },
    { "Flechettes",          "a_flechettes",      NULL,      false },
    { "Prox",                "a_prox",            NULL,      false },
    { "Compass",             "p_compass",         NULL,      true  },
    { "Cloak",               "p_cloaker",         NULL,      true  },
    { "IR Goggles",          "p_ir",              NULL,      true  },
    { "A-M Bomb",            "p_nuke",            NULL,      true  },
    { "Doppleganger",        "p_doppleganger",    NULL,      true  },
    { "vengeance sphere",    "p_vengeance",       NULL,      true  },
    { "hunter sphere",       "p_hunter",          NULL,      true  },
    { "defender sphere",     "p_defender",        NULL,      true  },
    { "Prox Launcher",       "w_proxlaunch",      NULL,      false },
    { "ETF Rifle",           "w_etf_rifle",       NULL,      false },
    { "Plasma Beam",         "w_heatbeam",        NULL,      false },
    { "Chainfist",           "w_chainfist",       NULL,      false },
    { "Legacy Head",         "i_health",          NULL,      false },
    { "Double Damage",       "p_double",          NULL,      true  },
    { "DualFire Damage",     "p_quadfire",        NULL,      true  },
    { "Ionripper",           "w_ripper",          NULL,      false },
    { "Phalanx",             "w_phallanx",        NULL,      false },
    { "Mag Slug",            "a_mslugs",          NULL,      false },
    { "Green Key",           "k_green",           NULL,      false },
    { "Health",              "i_health",          NULL,      false },
};

#define IW_FADE_MS      110     // open and close, in REAL milliseconds

/* THE RING, MEASURED OFF THE RERELEASE'S OWN WHEEL.  Every one of these is a
   fraction of the screen HEIGHT, never the width: the layout then holds its
   shape at any aspect ratio instead of stretching out on an ultrawide.

   It sits left of the crosshair rather than over it, which is the rerelease's
   placement and not an accident - time is slowed but you are still walking, so
   the wheel has no business covering the thing you are walking at. */
#define IW_OUTER        0.25f   // outer radius, in screen heights
#define IW_HUB          0.56f   // hub radius, as a fraction of the outer
#define IW_ICON         0.13f   // icon size, as a fraction of the outer radius
#define IW_SELECTED     1.45f   // how much bigger the one under the cursor is

enum { IW_MODE_ITEMS, IW_MODE_WEAPONS };

static struct {
    bool        active;                 // taking input - the key is still down
    unsigned    change_time;            // Sys_Milliseconds of the last open/close
    float       cursor_x, cursor_y;     // HUD pixels from the ring's centre
    int         mode;                   // IW_MODE_*, kept through the fade-out

    int         item[MAX_ITEMS];        // CS_ITEMS indices, in inventory order
    qhandle_t   pic[MAX_ITEMS];
    const char  *ammo[MAX_ITEMS];
    const char  *ammo_icon[MAX_ITEMS];  // the hub's ammo pic, NULL: iw_icons[]'s for ammo[]
    int         shown[MAX_ITEMS];       // CS_ITEMS index whose count goes under the icon
    int         count;

    // THE SELECTION IS THE ITEM, NOT THE SLOT.  The ring is rebuilt every frame
    // and firing the last rocket while it is open takes a slot out of the
    // middle of it - holding a slot number would slide the highlight onto
    // whatever moved up into it, and the release would then use that instead.
    int         sel_item;               // CS_ITEMS index, -1 when none
    int         selected;               // where sel_item sits this frame, or -1

    bool        key_taken;              // the down edge was ours, so the up is too

    float       cx, cy;                 // this frame's ring, in HUD pixels
    float       r_out, r_in;
} iw;

// REAL milliseconds throughout, never cls.realtime: the wheel is the thing
// slowing the clock down, so timing its own fade off the slowed clock would
// stretch the fade by four and leave the blur ramping for half a second.
static unsigned SCR_ItemWheelNow(void)
{
    return Sys_Milliseconds();
}

static bool SCR_ItemWheelEnabled(void)
{
    // rerelease only, by the same test the weapon bar makes: this is the one
    // game whose art has an icon for every item the wheel can show, and the
    // menu hides the option everywhere else (see fs_rerelease in q2rtx.menu).
    // Quake 1's own progs have no Quake II items to show (keys.c makes the
    // inventory key Quake's scoreboard there)
    return cl_itemwheel->integer && !Q_stricmp(cl.gamedir, "rerelease") && !cl.q1vm[0];
}

/*
==============
SCR_ItemWheelPhase

0 when the wheel is gone, 1 when it is fully up, and the fade in between.  The
blur, the slowdown and the ring's own opacity all come off this, so they can
never disagree about how far up it is.
==============
*/
float SCR_ItemWheelPhase(void)
{
    unsigned elapsed;
    float    f;

    // never opened this session, so there is nothing to be fading out of
    if (!iw.active && !iw.change_time)
        return 0.0f;

    elapsed = SCR_ItemWheelNow() - iw.change_time;
    f = min((float)elapsed / IW_FADE_MS, 1.0f);

    return iw.active ? f : 1.0f - f;
}

/*
==============
SCR_ItemWheelBlur

How hard to blur the world behind the ring, 0..1, for vkpt_bloom_update.  It is
the same fade the ring itself uses, so the blur arrives with the wheel instead
of snapping in under it.
==============
*/
float SCR_ItemWheelBlur(void)
{
    float   strength;

    if (!cl_itemwheel_blur)
        return 0.0f;

    // Not a toggle - it scales the wheel's own blur, which bloom.c already
    // pitches well below the menu's.  1 is that blur, 0 is none, and anything
    // between thins it out.  It reads as a switch at the ends, which is what
    // the archived 0 or 1 from before this was a dial still means.
    strength = Cvar_ClampValue(cl_itemwheel_blur, 0, 2);
    if (strength <= 0.0f)
        return 0.0f;

    // The shaping curve is the menu's, and it belongs on the FADE rather than
    // on the strength: it is what makes the blur arrive with the ring instead
    // of ramping in behind it.  Putting the strength through it as well would
    // mean half strength came out at six-sevenths of the blur.
    return powf(SCR_ItemWheelPhase(), 0.25f) * strength;
}

/*
==============
CL_GetTimeScale

What Com_Frame multiplies the frame's milliseconds by, on top of the timescale
cvar.  It lives here because the item wheel is the only thing that moves it:
holding the wheel up in single player slows the world to cl_itemwheel_slowmo,
ramped on the same fade as the ring so that time eases in and out rather than
stepping.

MULTIPLAYER IS LEFT ALONE ON PURPOSE.  The slowdown works by slowing the whole
host frame, server included, and one player's inventory key has no business
doing that to everybody else.  Demos too: a demo plays back at the speed it was
recorded at, whatever the viewer does with the wheel.
==============
*/
float CL_GetTimeScale(void)
{
    float   phase, scale;

    if (!cl_itemwheel_slowmo)
        return 1.0f;

    phase = SCR_ItemWheelPhase();
    if (phase <= 0.0f)
        return 1.0f;

    if (cls.state != ca_active || cl.maxclients != 1 || cls.demo.playback)
        return 1.0f;

    scale = Cvar_ClampValue(cl_itemwheel_slowmo, 0.05f, 1.0f);

    return 1.0f + (scale - 1.0f) * phase;
}

/*
==============
SCR_ItemWheelResolve

The ring's contents, rebuilt every frame it is up.  Cheap enough - a couple of
dozen names against the icon table - and it means picking something up, firing
off the last rocket, or being handed a key while the wheel is open all show up
straight away instead of on the next open.
==============
*/
static void SCR_ItemWheelResolve(void)
{
    int     i, j;

    iw.count = 0;

    // The weapon wheel is the weapon bar's list laid out round the ring: the
    // same names, icons and order, and the ammo count under each gun.
    if (iw.mode == IW_MODE_WEAPONS) {
        SCR_WeaponBarResolve();
        for (i = 0; i < WB_NUM_SLOTS; i++) {
            int slot = wb.order[i];

            if (!SCR_WeaponBarCarried(slot))
                continue;

            iw.item[iw.count] = wb.item[slot];
            iw.ammo[iw.count] = wb_slots[slot].ammo;
            iw.ammo_icon[iw.count] = wb_slots[slot].ammo_icon;
            iw.shown[iw.count] = wb.ammo[slot];
            iw.pic[iw.count] = wb.pic[slot];
            iw.count++;
        }
        goto reselect;
    }

    for (i = 0; i < MAX_ITEMS; i++) {
        const char *name = cl.configstrings[CS_ITEMS + i];

        if (cl.inventory[i] <= 0 || !*name)
            continue;

        for (j = 0; j < q_countof(iw_icons); j++)
            if (!strcmp(name, iw_icons[j].item))
                break;

        // Not on the ring, or not an item this game has a row for at all
        if (j == q_countof(iw_icons) || !iw_icons[j].wheel)
            continue;

        iw.item[iw.count] = i;
        iw.ammo[iw.count] = iw_icons[j].ammo;
        iw.ammo_icon[iw.count] = NULL;
        iw.shown[iw.count] = i;

        // An item whose icon is missing still goes on the ring, drawn as an
        // empty cell.  Losing it silently would be worse: the ring is the only
        // way to reach it while the wheel is switched on, and a powerup you
        // cannot see is a powerup you cannot use.
        iw.pic[iw.count] = R_RegisterPic2(iw_icons[j].icon);

        iw.count++;
    }

reselect:
    // Re-find the selection in the rebuilt list.  An item that ran out while
    // the wheel was up leaves the highlight nowhere rather than on a stranger.
    iw.selected = -1;
    for (i = 0; i < iw.count; i++)
        if (iw.item[i] == iw.sel_item) {
            iw.selected = i;
            break;
        }
}

// Where slot i sits on the ring: straight up for the first, then clockwise.
static void SCR_ItemWheelSlotPos(int slot, float radius, float *x, float *y)
{
    float theta = (2.0f * M_PI * slot) / iw.count;

    *x =  sinf(theta) * radius;
    *y = -cosf(theta) * radius;
}

// The slot the cursor is pointing at, or -1 while it is still in the hub.
//
// The hub is the dead zone, and it is the WHOLE hub rather than a smaller disc
// inside it: what the player sees is a hole with items around the edge of it,
// so "in the hole" and "chosen nothing" had better be the same place.  Selecting
// means pointing out at the band.
static int SCR_ItemWheelSlotAt(float x, float y)
{
    float   theta;
    int     slot;

    if (!iw.count)
        return -1;
    if (sqrtf(x * x + y * y) < iw.r_in)
        return -1;

    theta = atan2f(x, -y);
    if (theta < 0)
        theta += 2.0f * M_PI;

    slot = (int)(theta / (2.0f * M_PI) * iw.count + 0.5f);
    return slot % iw.count;
}

/*
==============
SCR_ItemWheelGeometry

Where the ring is and how big, in HUD pixels.  See the IW_ constants above for
where the numbers came from; the icons ride the middle of the band.
==============
*/
static void SCR_ItemWheelGeometry(void)
{
    float   margin;

    iw.r_out = scr.hud_height * IW_OUTER;
    iw.r_in  = iw.r_out * IW_HUB;

    // 0 centres it on screen, for anyone who would rather have it there
    if (cl_itemwheel_x->value > 0)
        iw.cx = scr.hud_height * Cvar_ClampValue(cl_itemwheel_x, 0, 2);
    else
        iw.cx = scr.hud_width * 0.5f;

    iw.cy = scr.hud_height * 0.5f;

    // however the cvar and the aspect ratio combine, the ring stays on screen
    margin = iw.r_out + 4;
    iw.cx = max(margin, min(iw.cx, scr.hud_width - margin));
}

/*
==============
SCR_ItemWheelOpen

Called from the key handler when the inventory key goes down.  "inven" goes to
the server for the same reason the old inventory screen sent it: svc_inventory
is the only thing that refreshes cl.inventory, and it is only sent in answer to
this.  The counts land a frame or two later, which is exactly what the fade-in
is covering.
==============
*/
static void SCR_ItemWheelOpen(int mode)
{
    if (iw.active)
        return;

    iw.active = true;
    iw.change_time = SCR_ItemWheelNow();
    iw.mode = mode;

    SCR_ItemWheelGeometry();
    SCR_ItemWheelResolve();

    // Opens on NOTHING, with the cursor parked in the middle.  Seeding it from
    // ps.stats[STAT_SELECTED_ITEM] was the obvious thing and it was wrong: it
    // armed a release the player had not aimed, so carrying a single item meant
    // every touch of the key used it.
    iw.sel_item = -1;
    iw.selected = -1;
    iw.cursor_x = iw.cursor_y = 0;

    // the weapon wheel needs only what this tree's game pushes every frame
    // anyway (G_SendInventory), so it leaves the inventory screen shut
    if (mode == IW_MODE_ITEMS)
        CL_ClientCommand("inven");
}

/*
==============
SCR_ItemWheelClose

The key came up.  Use what the cursor landed on, then put the server's own
inventory screen away - it was opened underneath us to get the counts, and
leaving it up would show the old list through the fade-out.
==============
*/
static void SCR_ItemWheelClose(bool commit)
{
    if (!iw.active)
        return;

    iw.active = false;
    iw.change_time = SCR_ItemWheelNow();

    if (commit && iw.selected >= 0)
        CL_ClientCommand(va("use %s", cl.configstrings[CS_ITEMS + iw.item[iw.selected]]));

    if (iw.mode == IW_MODE_ITEMS)
        CL_ClientCommand("putaway");
}

/*
==============
SCR_ItemWheelMouse

The mouse while the wheel is up: it drives the cursor and NOT the view.  The
cursor is clamped to the ring and can never leave it, so there is no way to
lose it off the edge of the screen and no way to aim it at nothing.

Returns true when it took the motion, which is what keeps the view still.
==============
*/
bool SCR_ItemWheelMouse(float dx, float dy)
{
    float   len;
    int     slot;

    if (!iw.active)
        return false;

    SCR_ItemWheelGeometry();

    iw.cursor_x += dx * Cvar_ClampValue(cl_itemwheel_sens, 0.1f, 10);
    iw.cursor_y += dy * Cvar_ClampValue(cl_itemwheel_sens, 0.1f, 10);

    // Clamped to the outer edge rather than to the icon ring, so pushing the
    // mouse hard in a direction still reads as "that one" - the cursor piles
    // up against the rim it is pointing through.
    len = sqrtf(iw.cursor_x * iw.cursor_x + iw.cursor_y * iw.cursor_y);
    if (len > iw.r_out && len > 0) {
        iw.cursor_x *= iw.r_out / len;
        iw.cursor_y *= iw.r_out / len;
    }

    // Out on the band the cursor names a slot; back in the hub it names none.
    // Passing through the middle on the way from one item to another therefore
    // disarms the release for those few frames, which is the point: the middle
    // has to be a real choice, or there is no way to open the wheel and decide
    // against it without using something.
    slot = SCR_ItemWheelSlotAt(iw.cursor_x, iw.cursor_y);

    iw.selected = slot;
    iw.sel_item = slot >= 0 ? iw.item[slot] : -1;

    return true;
}

/*
==============
SCR_ItemWheelStick

A gamepad's look stick while the wheel is up (input.c, x right / y down, past
its dead zone): it points at the item in its direction. Let go, it keeps the
last one named, so releasing the button picks what the stick last pointed at.
Returns true when it took the stick, which keeps the view still.
==============
*/
bool SCR_ItemWheelStick(float x, float y)
{
    float   len;
    int     slot;

    if (!iw.active)
        return false;

    len = sqrtf(x * x + y * y);
    if (len < 0.35f)
        return true;    // too little to point with; the view stays still

    SCR_ItemWheelGeometry();

    // out on the band, where the mouse's cursor names a slot
    iw.cursor_x = x / len * iw.r_out;
    iw.cursor_y = y / len * iw.r_out;

    slot = SCR_ItemWheelSlotAt(iw.cursor_x, iw.cursor_y);
    if (slot >= 0) {
        iw.selected = slot;
        iw.sel_item = iw.item[slot];
    }
    return true;
}

/*
==============
SCR_ItemWheelKey

The inventory key, down and up, from Key_Event.  Returns true when the wheel
took it - the caller must then NOT run the binding, or the server would get an
"inven" of its own on top of the one SCR_ItemWheelOpen sends.

An autorepeat is swallowed rather than ignored, because the key being held down
is the whole interface.
==============
*/
bool SCR_ItemWheelKey(bool down, bool autorepeat)
{
    if (!down) {
        bool taken = iw.key_taken;

        // Taken even when the wheel has already closed itself underneath us -
        // the menu opening is enough to do that - because the alternative is
        // handing the up edge back and having the binding open the old
        // inventory list on the way out of a gesture that is already over.
        iw.key_taken = false;
        // a wheel +wheel opened is that key's to close
        if (taken)
            SCR_ItemWheelClose(true);
        return taken;
    }

    if (autorepeat)
        return iw.key_taken;

    if (iw.active)
        return true;
    if (cls.state != ca_active || cls.demo.playback)
        return false;
    if (!SCR_ItemWheelEnabled())
        return false;
    // dead players get the old screen; there is nothing to pick anyway
    if (cl.frame.ps.stats[STAT_HEALTH] <= 0)
        return false;

    SCR_ItemWheelOpen(IW_MODE_ITEMS);
    iw.key_taken = true;
    return true;
}

/*
==============
SCR_WheelDown / SCR_WheelUp

+wheel / -wheel and +wheel2 / -wheel2.  These are button commands, so the key
coming up arrives as the - half on its own, with no key hook needed.  Only one
wheel is up at a time; a second wheel key while one is open is ignored, and a
wheel the inventory key opened is that key's to close.
==============
*/
static void SCR_WheelDown(int mode)
{
    if (iw.active)
        return;

    if (cls.state != ca_active || cls.demo.playback || cls.key_dest != KEY_GAME)
        return;

    if (!SCR_ItemWheelEnabled() || cl.frame.ps.stats[STAT_HEALTH] <= 0) {
        // what the inventory key gives in the same case: the old list
        if (mode == IW_MODE_ITEMS)
            CL_ClientCommand("inven");
        return;
    }

    SCR_ItemWheelOpen(mode);
}

static void SCR_WheelUp(int mode)
{
    if (iw.active && iw.mode == mode && !iw.key_taken)
        SCR_ItemWheelClose(true);
}

static void SCR_WeaponWheelDown_f(void)     { SCR_WheelDown(IW_MODE_WEAPONS); }
static void SCR_WeaponWheelUp_f(void)       { SCR_WheelUp(IW_MODE_WEAPONS); }
static void SCR_EquipmentWheelDown_f(void)  { SCR_WheelDown(IW_MODE_ITEMS); }
static void SCR_EquipmentWheelUp_f(void)    { SCR_WheelUp(IW_MODE_ITEMS); }

/*
==============
SCR_ItemWheelAbort

Anything that takes the player out of the wheel without a key up - a level
change, a disconnect, the console or the menu stealing focus, dying with it
open - has to come through here, or the blur and the slowdown are left switched
on with nothing on screen to explain them.  Nothing is used: the player never
finished the gesture.
==============
*/
void SCR_ItemWheelAbort(void)
{
    SCR_ItemWheelClose(false);
}

static void SCR_ItemWheelThink(void)
{
    if (!iw.active)
        return;

    if (cls.state != ca_active || cls.key_dest != KEY_GAME ||
        cl.frame.ps.stats[STAT_HEALTH] <= 0 || !SCR_ItemWheelEnabled())
        SCR_ItemWheelAbort();
}

/*
==============
SCR_FillRing

A filled annulus out of horizontal fills, one per scanline, with the first and
last pixel of each span faded by its coverage.  There is no circle in the 2D
API and no way to hand it one: a pic would have to be authored, shipped and
then scaled, and it would still be the wrong size at some resolution.  The few
hundred quads this costs all land in the single instanced draw the 2D layer
already makes, so doing it in software here costs a few hundred structs in a
buffer that has room for sixteen thousand.

r_in <= 0 gives a filled disc.
==============
*/
static void SCR_FillRing(float cx, float cy, float r_out, float r_in, uint32_t color)
{
    int     y, top, bottom;
    int     alpha = (color >> 24) & 0xff;

    if (r_out <= 0 || !alpha)
        return;

    top = (int)floorf(cy - r_out);
    bottom = (int)ceilf(cy + r_out);

    for (y = top; y <= bottom; y++) {
        float   dy = y + 0.5f - cy;
        float   xo, xi;
        float   spans[2][2];
        int     i, n;

        if (fabsf(dy) >= r_out)
            continue;

        xo = sqrtf(r_out * r_out - dy * dy);
        xi = (r_in > 0 && fabsf(dy) < r_in) ? sqrtf(r_in * r_in - dy * dy) : 0;

        if (xi > 0) {
            spans[0][0] = cx - xo; spans[0][1] = cx - xi;
            spans[1][0] = cx + xi; spans[1][1] = cx + xo;
            n = 2;
        } else {
            spans[0][0] = cx - xo; spans[0][1] = cx + xo;
            n = 1;
        }

        for (i = 0; i < n; i++) {
            float   x0 = spans[i][0], x1 = spans[i][1];
            int     ix0 = (int)ceilf(x0), ix1 = (int)floorf(x1);

            // Sub-pixel caps.  Without them the rim steps in whole pixels and
            // a ring this large reads as a polygon rather than a circle.
            if (ix0 > x0)
                R_DrawFill32(ix0 - 1, y, 1, 1,
                             (color & 0x00ffffff) | ((int)(alpha * (ix0 - x0)) << 24));
            if (x1 > ix1)
                R_DrawFill32(ix1, y, 1, 1,
                             (color & 0x00ffffff) | ((int)(alpha * (x1 - ix1)) << 24));

            if (ix1 > ix0)
                R_DrawFill32(ix0, y, ix1 - ix0, 1, color);
        }
    }
}

// The cursor, rasterised as an arbitrary triangle so it can point wherever the
// mouse is pointing.  For each scanline, intersect the three edges with it and
// fill between the two crossings.
static void SCR_FillTriangle(const float p[3][2], uint32_t color)
{
    int     y, top, bottom;

    top    = (int)floorf(min(p[0][1], min(p[1][1], p[2][1])));
    bottom = (int)ceilf (max(p[0][1], max(p[1][1], p[2][1])));

    for (y = top; y <= bottom; y++) {
        float   sy = y + 0.5f;
        float   xs[3];
        int     n = 0, i, x0, x1;

        for (i = 0; i < 3; i++) {
            const float *a = p[i], *b = p[(i + 1) % 3];

            if ((a[1] <= sy) == (b[1] <= sy))
                continue;   // this edge does not cross this scanline
            xs[n++] = a[0] + (sy - a[1]) * (b[0] - a[0]) / (b[1] - a[1]);
        }

        if (n < 2)
            continue;

        x0 = (int)floorf(min(xs[0], xs[1]));
        x1 = (int)ceilf (max(xs[0], xs[1]));
        if (x1 > x0)
            R_DrawFill32(x0, y, x1 - x0, 1, color);
    }
}

/*
==============
SCR_DrawItemWheelHub

The middle of the ring: what is highlighted, and - when using it spends
something - the icon and count of what it spends.  That is why there is ammo in
a wheel with no ammo on it: a power shield reads out the cells it will drain,
because the number that decides whether picking it is worth anything is the
cell count, not the one shield you are carrying.
==============
*/
static void SCR_DrawItemWheelHub(float cx, float cy, float alpha)
{
    const char  *name, *ammo;
    int         i, ammo_item = -1;
    float       icon_sz, y;
    int         digit_w, digit_h, block;

    if (iw.selected < 0)
        return;

    name = cl.configstrings[CS_ITEMS + iw.item[iw.selected]];
    ammo = iw.ammo[iw.selected];

    if (ammo)
        for (i = 0; i < MAX_ITEMS; i++)
            if (!strcmp(cl.configstrings[CS_ITEMS + i], ammo)) {
                ammo_item = i;
                break;
            }

    // the hub is small, so the whole block is measured first and then centred
    // in it rather than hung off a fixed offset that only suits one of the two
    // layouts
    icon_sz = iw.r_in * 0.32f;
    digit_h = max((int)(icon_sz * 1.15f), 10);
    digit_w = max((int)(digit_h * 0.7f), 6);

    block = CHAR_HEIGHT;
    if (ammo_item >= 0)
        block += (int)icon_sz + 4 + digit_h;

    y = cy - block / 2.0f;

    R_SetAlpha(alpha);
    HUD_DrawCenterString((int)cx, (int)y, name);
    y += CHAR_HEIGHT + 4;

    if (ammo_item >= 0) {
        qhandle_t pic = 0;

        // a Quake III gun's: Quake III's own ammo icon
        if (iw.ammo_icon[iw.selected])
            pic = R_RegisterPic2(iw.ammo_icon[iw.selected]);
        else for (i = 0; i < q_countof(iw_icons); i++)
            if (!strcmp(iw_icons[i].item, ammo)) {
                pic = R_RegisterPic2(iw_icons[i].icon);
                break;
            }

        if (pic)
            R_DrawStretchPic(cx - icon_sz / 2, y, icon_sz, icon_sz, pic);
        y += icon_sz + 2;

        SCR_DrawHudDigits((int)cx, (int)y, 0, cl.inventory[ammo_item], digit_w, digit_h);
    }
}

static void SCR_DrawItemWheelCursor(float cx, float cy, int alpha)
{
    float   len, dx, dy, px, py;
    float   tri[3][2];
    float   size = max(6.0f, iw.r_out * 0.055f);

    len = sqrtf(iw.cursor_x * iw.cursor_x + iw.cursor_y * iw.cursor_y);

    // AN ARROW MEANS SOMETHING IS SELECTED.  With nothing chosen the cursor is
    // a dot instead: an arrow drifting around the hub still points at whatever
    // slot it happens to be aimed at, which is the wheel claiming a selection
    // that a release would not honour.  Dead centre it would have no direction
    // to point in at all.
    if (iw.selected < 0 || len < 1.0f) {
        SCR_FillRing(cx + iw.cursor_x, cy + iw.cursor_y, size * 0.5f, 0,
                     MakeColor(255, 255, 255, alpha));
        return;
    }

    dx = iw.cursor_x / len;
    dy = iw.cursor_y / len;

    px = -dy;   // perpendicular, for the base corners
    py =  dx;

    tri[0][0] = cx + iw.cursor_x + dx * size;
    tri[0][1] = cy + iw.cursor_y + dy * size;
    tri[1][0] = cx + iw.cursor_x - dx * size + px * size * 0.8f;
    tri[1][1] = cy + iw.cursor_y - dy * size + py * size * 0.8f;
    tri[2][0] = cx + iw.cursor_x - dx * size - px * size * 0.8f;
    tri[2][1] = cy + iw.cursor_y - dy * size - py * size * 0.8f;

    SCR_FillTriangle(tri, MakeColor(255, 255, 255, alpha));
}

static void SCR_DrawItemWheel(void)
{
    float       phase = SCR_ItemWheelPhase();
    float       base, alpha, icon_sz, ring, cx, cy;
    int         i, a, held;

    if (phase <= 0.0f)
        return;

    // Kept resolving through the fade-out as well: the ring is still on screen
    // and an item used on release disappears from it, which is the feedback
    // that says the release was taken.
    SCR_ItemWheelGeometry();
    SCR_ItemWheelResolve();

    base = Cvar_ClampValue(scr_alpha, 0, 1);
    alpha = phase * base;
    a = (int)(alpha * 255);

    cx = iw.cx;
    cy = iw.cy;

    // The band itself.  Dark and mostly opaque, because the blur behind it is
    // there to make the ICONS readable, not to make the band decorative.
    SCR_FillRing(cx, cy, iw.r_out, iw.r_in, MakeColor(24, 24, 28, (int)(alpha * 216)));

    ring = (iw.r_out + iw.r_in) * 0.5f;

    // Give up icon size before the icons start touching each other.  Carrying
    // every powerup at once is rare, but the band has to hold them when it
    // happens rather than overlap them.
    icon_sz = iw.r_out * IW_ICON;
    if (iw.count)
        icon_sz = min(icon_sz, 2.0f * M_PI * ring / iw.count * 0.8f);
    icon_sz = max(icon_sz, 8.0f);

    // the gun in your hands, which the weapon wheel marks
    held = -1;
    if (iw.mode == IW_MODE_WEAPONS) {
        held = SCR_WeaponBarHeld();
        held = held >= 0 ? wb.item[held] : -1;
    }

    // An empty ring is still drawn.  Holding the key with nothing to pick has
    // to LOOK like nothing to pick, not like the wheel failed to open.
    for (i = 0; i < iw.count; i++) {
        float   x, y, sz = icon_sz;
        int     item = iw.item[i];
        int     ia = a;
        int     n;

        SCR_ItemWheelSlotPos(i, ring, &x, &y);
        x += cx;
        y += cy;

        // the one under the cursor is bigger and at full strength; the rest
        // are held back, so the selection reads at a glance
        if (i == iw.selected)
            sz *= IW_SELECTED;
        else
            ia = (int)(alpha * 165);

        if (item == held)
            SCR_FillRing(x, y, sz * 0.72f, sz * 0.6f, MakeColor(255, 255, 255, ia / 2));

        if (iw.pic[i]) {
            R_SetAlpha(ia / 255.0f);
            R_DrawStretchPic(x - sz / 2, y - sz / 2, sz, sz, iw.pic[i]);
            R_SetAlpha(base);
        } else {
            SCR_FillRing(x, y, sz * 0.5f, sz * 0.35f, MakeColor(150, 150, 150, ia));
        }

        // Counts only where they mean something.  A key or a powerup you hold
        // one of would otherwise say "1" under every icon, which is noise.  A
        // gun shows its ammo, empty included, in the red digits when it is.
        n = iw.shown[i] >= 0 ? cl.inventory[iw.shown[i]] : -1;
        if (iw.mode == IW_MODE_WEAPONS ? n >= 0 : n > 1)
            SCR_DrawHudDigits((int)x, (int)(y + sz / 2), n ? 0 : 1, n,
                              max((int)(sz * 5 / 16), 4), max((int)(sz * 9 / 16), 6));
    }

    SCR_DrawItemWheelHub(cx, cy, alpha);

    SCR_DrawItemWheelCursor(cx, cy, a);

    R_SetAlpha(base);
}

#define DISPLAY_ITEMS   17

static void SCR_DrawInventory(void)
{
    int     i;
    int     num, selected_num, item;
    int     index[MAX_ITEMS];
    char    string[MAX_STRING_CHARS];
    int     x, y;
    char    *bind;
    int     selected;
    int     top;

    if (!(cl.frame.ps.stats[STAT_LAYOUTS] & 2))
        return;

    // The wheel is what opened this, and it is drawing the same
    // inventory in a shape of its own.
    if (SCR_ItemWheelPhase() > 0.0f)
        return;

    selected = cl.frame.ps.stats[STAT_SELECTED_ITEM];

    num = 0;
    selected_num = 0;
    for (i = 0; i < MAX_ITEMS; i++) {
        if (i == selected) {
            selected_num = num;
        }
        if (cl.inventory[i]) {
            index[num++] = i;
        }
    }

    // determine scroll point
    top = selected_num - DISPLAY_ITEMS / 2;
    if (top > num - DISPLAY_ITEMS) {
        top = num - DISPLAY_ITEMS;
    }
    if (top < 0) {
        top = 0;
    }

    x = (scr.hud_width - 256) / 2;
    y = (scr.hud_height - 240) / 2;

    R_DrawPic(x, y + 8, scr.inven_pic);
    y += 24;
    x += 24;

    HUD_DrawString(x, y, "hotkey ### item");
    y += CHAR_HEIGHT;

    HUD_DrawString(x, y, "------ --- ----");
    y += CHAR_HEIGHT;

    for (i = top; i < num && i < top + DISPLAY_ITEMS; i++) {
        item = index[i];
        // search for a binding
        Q_concat(string, sizeof(string), "use ", cl.configstrings[CS_ITEMS + item]);
        bind = Key_GetBinding(string);

        Q_snprintf(string, sizeof(string), "%6s %3i %s",
                   bind, cl.inventory[item], cl.configstrings[CS_ITEMS + item]);

        if (item != selected) {
            HUD_DrawAltString(x, y, string);
        } else {    // draw a blinky cursor by the selected item
            HUD_DrawString(x, y, string);
            if ((cls.realtime >> 8) & 1) {
                R_DrawChar(x - CHAR_WIDTH, y, 0, 15, scr.font_pic);
            }
        }

        y += CHAR_HEIGHT;
    }
}

static void SCR_DrawSelectedItemName(int x, int y, int item)
{
    static int display_item = -1;
    static int display_start_time = 0;

    float duration = 0.f;
    if (display_item != item)
    {
        display_start_time = Sys_Milliseconds();
        display_item = item;
    }
    else
    {
        duration = (float)(Sys_Milliseconds() - display_start_time) * 0.001f;
    }

    float alpha;
    if (scr_showitemname->integer < 2)
        alpha = max(0.f, min(1.f, 5.f - 4.f * duration)); // show and hide
    else
        alpha = 1; // always show

    if (alpha > 0.f)
    {
        R_SetAlpha(alpha * scr_alpha->value);

        int index = CS_ITEMS + item;
        HUD_DrawString(x, y, cl.configstrings[index]);

        R_SetAlpha(scr_alpha->value);
    }
}

// Read a stat by the index a layout program names.
//
// [rerelease] The remaster's status bar addresses 64 stats and ours carries
// MAX_STATS; the ones above that drive HUD features we do not draw - the
// weapon wheel, the team compass, its own health bars - so while one of its
// demos is playing an out of range index reads as zero rather than dropping
// the demo on the floor. Everywhere else it is still a bug in the layout
// program and still says so.
static int SCR_LayoutStat(int index)
{
    if (index < 0 || index >= MAX_STATS) {
        if (cl.kex_protocol)
            return 0;
        Com_Error(ERR_DROP, "%s: invalid stat index", __func__);
    }
    return cl.frame.ps.stats[index];
}

/*
==============
The rerelease's layout table, which its end of unit screen is built from:
"start_table <n> <heading>..." names n columns, "table_row <n> <cell>..." adds
a row (cells past n left blank), and "draw_table" draws the lot as a boxed
grid centred on the cursor x with its top at the cursor y. Columns are as
wide as their widest cell; headings are centred, the first column is left
aligned and the rest right aligned, as the rerelease draws them.
==============
*/
#define MAX_TABLE_ROWS      11      // eight levels, the headings, the totals and a spacer
#define MAX_TABLE_COLUMNS   6
#define TABLE_ROW_HEIGHT    10

static struct {
    char    cells[MAX_TABLE_ROWS][MAX_TABLE_COLUMNS][24];
    int     widths[MAX_TABLE_COLUMNS];  // in characters
    int     num_rows;
    int     num_columns;
} scr_table;

// the rerelease names its headings by localization key
static const char *SCR_LayoutTableText(const char *token)
{
    static const char *const keys[][2] = {
        { "$m_eou_level",   "Level" },
        { "$m_eou_kills",   "Kills" },
        { "$m_eou_secrets", "Secrets" },
        { "$m_eou_time",    "Time" },
    };
    int i;

    for (i = 0; i < q_countof(keys); i++)
        if (!Q_stricmp(token, keys[i][0]))
            return keys[i][1];

    return token;
}

static void SCR_LayoutTableCells(const char **s, int row)
{
    char    *token;
    int     i, n;

    n = atoi(COM_Parse(s));
    for (i = 0; i < n; i++) {
        token = COM_Parse(s);
        if (row < MAX_TABLE_ROWS && i < MAX_TABLE_COLUMNS) {
            Q_strlcpy(scr_table.cells[row][i], SCR_LayoutTableText(token), sizeof(scr_table.cells[0][0]));
            scr_table.widths[i] = max(scr_table.widths[i], (int)strlen(scr_table.cells[row][i]));
        }
    }

    if (row < MAX_TABLE_ROWS)
        for (; i < MAX_TABLE_COLUMNS; i++)
            scr_table.cells[row][i][0] = 0;
}

static void SCR_LayoutTableStart(const char **s)
{
    const char  *p = *s;
    int         n;

    memset(&scr_table, 0, sizeof(scr_table));

    // not inside min(): the macro would parse a second token, the first
    // heading, and every table came out with no columns
    n = atoi(COM_Parse(&p));
    scr_table.num_columns = min(n, MAX_TABLE_COLUMNS);
    SCR_LayoutTableCells(s, 0);
    scr_table.num_rows = 1;
}

static void SCR_LayoutTableRow(const char **s)
{
    SCR_LayoutTableCells(s, scr_table.num_rows);
    if (scr_table.num_rows < MAX_TABLE_ROWS)
        scr_table.num_rows++;
}

static void SCR_LayoutTableDraw(int x, int y)
{
    int     i, r, w, h, cx, len;

    if (!scr_table.num_rows || scr_table.num_columns <= 0)
        return;

    w = -CHAR_WIDTH;
    for (i = 0; i < scr_table.num_columns; i++)
        w += (scr_table.widths[i] + 1) * CHAR_WIDTH;
    h = scr_table.num_rows * TABLE_ROW_HEIGHT;

    x -= w / 2;
    y += CHAR_HEIGHT;

    R_DrawFill32(x - 8, y - 6, w + 16, h + 10, MakeColor(0, 0, 0, 230));
    R_DrawFill32(x - 8, y - 6, w + 16, 1, MakeColor(128, 128, 128, 255));
    R_DrawFill32(x - 8, y + h + 3, w + 16, 1, MakeColor(128, 128, 128, 255));
    R_DrawFill32(x - 8, y - 5, 1, h + 8, MakeColor(128, 128, 128, 255));
    R_DrawFill32(x + w + 7, y - 5, 1, h + 8, MakeColor(128, 128, 128, 255));

    for (i = 0; i < scr_table.num_columns; i++) {
        for (r = 0; r < scr_table.num_rows; r++) {
            const char *text = scr_table.cells[r][i];

            len = strlen(text);
            if (r == 0)
                cx = x + (scr_table.widths[i] - len) * CHAR_WIDTH / 2;
            else if (i != 0)
                cx = x + (scr_table.widths[i] - len) * CHAR_WIDTH;
            else
                cx = x;

            if (r == 0)
                HUD_DrawAltString(cx, y + r * TABLE_ROW_HEIGHT, text);
            else
                HUD_DrawString(cx, y + r * TABLE_ROW_HEIGHT, text);
        }
        x += (scr_table.widths[i] + 1) * CHAR_WIDTH;
    }
}

static void SCR_ExecuteLayoutString(const char *s)
{
    char    buffer[MAX_QPATH];
    int     x, y;
    int     value;
    char    *token;
    int     width;
    int     index;
    clientinfo_t    *ci;

    if (!s[0])
        return;

    x = 0;
    y = 0;

    while (s) {
        token = COM_Parse(&s);
        if (token[2] == 0) {
            if (token[0] == 'x') {
                if (token[1] == 'l') {
                    token = COM_Parse(&s);
                    x = atoi(token);
                    continue;
                }

                if (token[1] == 'r') {
                    token = COM_Parse(&s);
                    x = scr.hud_width + atoi(token);
                    continue;
                }

                if (token[1] == 'v') {
                    token = COM_Parse(&s);
                    x = scr.hud_width / 2 - 160 + atoi(token);
                    continue;
                }
            }

            if (token[0] == 'y') {
                if (token[1] == 't') {
                    token = COM_Parse(&s);
                    y = atoi(token);
                    continue;
                }

                if (token[1] == 'b') {
                    token = COM_Parse(&s);
                    y = scr.hud_height + atoi(token);
                    continue;
                }

                if (token[1] == 'v') {
                    token = COM_Parse(&s);
                    y = scr.hud_height / 2 - 120 + atoi(token);
                    continue;
                }
            }
        }

        if (!strcmp(token, "pic")) {
            // draw a pic from a stat number; `value` keeps which stat, for the
            // STAT_SELECTED_ICON test below
            token = COM_Parse(&s);
            value = atoi(token);
            if (scr_q3_hud && SCR_Q3HudDrawsStat(value))
                continue;   // Quake III's HUD has it (hud_q3.c)
            index = SCR_LayoutStat(value);
            if (index < 0 || index >= MAX_IMAGES) {
                if (!cl.kex_protocol)
                    Com_Error(ERR_DROP, "%s: invalid pic index", __func__);
                continue;   // rerelease demo: an icon we have no slot for
            }
            token = cl.configstrings[CS_IMAGES + index];
            if (token[0] && cl.image_precache[index]) {
                R_DrawPic(x, y, cl.image_precache[index]);
            }

            if (value == STAT_SELECTED_ICON && scr_showitemname->integer)
            {
                SCR_DrawSelectedItemName(x + 32, y + 8, cl.frame.ps.stats[STAT_SELECTED_ITEM]);
            }
            continue;
        }

        if (!strcmp(token, "client")) {
            // draw a deathmatch client block
            int     score, ping, time;

            token = COM_Parse(&s);
            x = scr.hud_width / 2 - 160 + atoi(token);
            token = COM_Parse(&s);
            y = scr.hud_height / 2 - 120 + atoi(token);

            token = COM_Parse(&s);
            value = atoi(token);
            if (value < 0 || value >= MAX_CLIENTS) {
                Com_Error(ERR_DROP, "%s: invalid client index", __func__);
            }
            ci = &cl.clientinfo[value];

            token = COM_Parse(&s);
            score = atoi(token);

            token = COM_Parse(&s);
            ping = atoi(token);

            token = COM_Parse(&s);
            time = atoi(token);

            HUD_DrawAltString(x + 32, y, ci->name);
            HUD_DrawString(x + 32, y + CHAR_HEIGHT, "Score: ");
            Q_snprintf(buffer, sizeof(buffer), "%i", score);
            HUD_DrawAltString(x + 32 + 7 * CHAR_WIDTH, y + CHAR_HEIGHT, buffer);
            Q_snprintf(buffer, sizeof(buffer), "Ping:  %i", ping);
            HUD_DrawString(x + 32, y + 2 * CHAR_HEIGHT, buffer);
            Q_snprintf(buffer, sizeof(buffer), "Time:  %i", time);
            HUD_DrawString(x + 32, y + 3 * CHAR_HEIGHT, buffer);

            if (!ci->icon) {
                ci = &cl.baseclientinfo;
            }
            // a Quake III icon is 64x64, Quake's face 24x24: in the Quake
            // II one's 32x32
            if (ci->q3.q3 || ci->q1)
                R_DrawStretchPic(x, y, 32, 32, ci->icon);
            else
                R_DrawPic(x, y, ci->icon);
            continue;
        }

        if (!strcmp(token, "ctf")) {
            // draw a ctf client block
            int     score, ping;

            token = COM_Parse(&s);
            x = scr.hud_width / 2 - 160 + atoi(token);
            token = COM_Parse(&s);
            y = scr.hud_height / 2 - 120 + atoi(token);

            token = COM_Parse(&s);
            value = atoi(token);
            if (value < 0 || value >= MAX_CLIENTS) {
                Com_Error(ERR_DROP, "%s: invalid client index", __func__);
            }
            ci = &cl.clientinfo[value];

            token = COM_Parse(&s);
            score = atoi(token);

            token = COM_Parse(&s);
            ping = atoi(token);
            if (ping > 999)
                ping = 999;

            Q_snprintf(buffer, sizeof(buffer), "%3d %3d %-12.12s",
                       score, ping, ci->name);
            if (value == cl.frame.clientNum) {
                HUD_DrawAltString(x, y, buffer);
            } else {
                HUD_DrawString(x, y, buffer);
            }
            continue;
        }

        if (!strcmp(token, "picn")) {
            // draw a pic from a name
            token = COM_Parse(&s);
            R_DrawPic(x, y, R_RegisterPic2(token));
            continue;
        }

        if (!strcmp(token, "num")) {
            // draw a number
            token = COM_Parse(&s);
            width = atoi(token);
            token = COM_Parse(&s);
            index = atoi(token);
            // Quake III's HUD: the powerup timer, and the frags when its
            // score boxes are up; Team Arena's, CTF's caps and the skulls
            if (scr_q3_hud && (index == STAT_TIMER || (index == STAT_FRAGS && (scr_q3_hud & Q3HUD_SCORES)) ||
                               ((scr_q3_hud & Q3HUD_TA) && SCR_Q3HudDrawsStat(index))))
                continue;
            value = SCR_LayoutStat(index);
            HUD_DrawNumber(x, y, 0, width, value);
            continue;
        }

        // Quake III's HUD draws health, ammo and armor its own way
        if (scr_q3_hud && (!strcmp(token, "hnum") || !strcmp(token, "anum") || !strcmp(token, "rnum")))
            continue;

        if (!strcmp(token, "hnum")) {
            // health number
            int     color;

            width = 3;
            value = cl.frame.ps.stats[STAT_HEALTH];
            if (value > 25)
                color = 0;  // green
            else if (value > 0)
                color = ((cl.frame.number / CL_FRAMEDIV) >> 2) & 1;     // flash
            else
                color = 1;

            if (cl.frame.ps.stats[STAT_FLASHES] & 1)
                R_DrawPic(x, y, scr.field_pic);

            HUD_DrawNumber(x, y, color, width, value);
            continue;
        }

        if (!strcmp(token, "anum")) {
            // ammo number
            int     color;

            width = 3;
            value = cl.frame.ps.stats[STAT_AMMO];
            if (value > 5)
                color = 0;  // green
            else if (value >= 0)
                color = ((cl.frame.number / CL_FRAMEDIV) >> 2) & 1;     // flash
            else
                continue;   // negative number = don't show

            if (cl.frame.ps.stats[STAT_FLASHES] & 4)
                R_DrawPic(x, y, scr.field_pic);

            HUD_DrawNumber(x, y, color, width, value);
            continue;
        }

        if (!strcmp(token, "rnum")) {
            // armor number
            int     color;

            width = 3;
            value = cl.frame.ps.stats[STAT_ARMOR];
            if (value < 1)
                continue;

            color = 0;  // green

            if (cl.frame.ps.stats[STAT_FLASHES] & 2)
                R_DrawPic(x, y, scr.field_pic);

            HUD_DrawNumber(x, y, color, width, value);
            continue;
        }

        if (!strcmp(token, "stat_string")) {
            token = COM_Parse(&s);
            if (scr_q3_hud && atoi(token) == STAT_PICKUP_STRING)
                continue;   // Quake III's HUD has the pickup
            index = SCR_LayoutStat(atoi(token));
            // the stat holds a configstring index in the sender's own layout
            // (CS_PLAYERSKINS + n for "Chasing <name>"), which for a stock
            // server or demo is not ours
            if (cl.old_configstrings)
                index = CL_RemapOldConfigstring(index);
            if (index < 0 || index >= MAX_CONFIGSTRINGS) {
                if (!cl.kex_protocol)
                    Com_Error(ERR_DROP, "%s: invalid string index", __func__);
                continue;   // rerelease demo: a string we did not keep
            }
            HUD_DrawString(x, y, cl.configstrings[index]);
            continue;
        }

        if (!strcmp(token, "cstring")) {
            token = COM_Parse(&s);
            HUD_DrawCenterString(x + 320 / 2, y, token);
            continue;
        }

        if (!strcmp(token, "cstring2")) {
            token = COM_Parse(&s);
            HUD_DrawAltCenterString(x + 320 / 2, y, token);
            continue;
        }

        if (!strcmp(token, "string")) {
            token = COM_Parse(&s);
            HUD_DrawString(x, y, token);
            continue;
        }

        if (!strcmp(token, "string2")) {
            token = COM_Parse(&s);
            HUD_DrawAltString(x, y, token);
            continue;
        }

        if (!strcmp(token, "if")) {
            token = COM_Parse(&s);
            index = atoi(token);
            value = SCR_LayoutStat(index);
            // Quake III's HUD says whom a spectator follows its own way
            if (scr_q3_hud && index == STAT_CHASE)
                value = 0;
            if (!value) {   // skip to endif
                while (strcmp(token, "endif")) {
                    token = COM_Parse(&s);
                    if (!s) {
                        break;
                    }
                }
            }
            continue;
        }

        // [rerelease] the server frame test the end of unit screen uses to
        // hold back its "press any button" line
        if (!strcmp(token, "ifgef")) {
            token = COM_Parse(&s);
            if (cl.frame.number < atoi(token)) {
                while (strcmp(token, "endif")) {
                    token = COM_Parse(&s);
                    if (!s) {
                        break;
                    }
                }
            }
            continue;
        }

        if (!strcmp(token, "start_table")) {
            SCR_LayoutTableStart(&s);
            continue;
        }

        if (!strcmp(token, "table_row")) {
            SCR_LayoutTableRow(&s);
            continue;
        }

        if (!strcmp(token, "draw_table")) {
            SCR_LayoutTableDraw(x, y);
            continue;
        }

        if (!strcmp(token, "color")) {
            color_t     color;

            token = COM_Parse(&s);
            if (SCR_ParseColor(token, &color)) {
                color.u8[3] *= scr_alpha->value;
                R_SetColor(color.u32);
            }
            continue;
        }
    }

    R_ClearColor();
    R_SetAlpha(scr_alpha->value);
}

//=============================================================================

static void SCR_DrawPause(void)
{
    int x, y;

    if (!sv_paused->integer)
        return;
    if (!cl_paused->integer)
        return;
    if (scr_showpause->integer != 1)
        return;

    x = (scr.hud_width - scr.pause_width) / 2;
    y = (scr.hud_height - scr.pause_height) / 2;

    R_DrawPic(x, y, scr.pause_pic);
}

static void SCR_DrawLoading(void)
{
    int x, y;

    if (!scr.draw_loading)
        return;

    scr.draw_loading = false;

    // Doom 3's own is up (SCR_DrawActive): not Quake II's plaque over it
    if (CL_D3_Loading())
        return;

    R_SetScale(scr.hud_scale);

    x = (r_config.width * scr.hud_scale - scr.loading_width) / 2;
    y = (r_config.height * scr.hud_scale - scr.loading_height) / 2;

    R_DrawPic(x, y, scr.loading_pic);

    R_SetScale(1.0f);
}

/*
=================
SCR_ProjectPoint

World point -> hud coordinates. Returns false if the point is behind the
camera and `clamp_edge` is not set; with it, a point behind you is pushed hard
off the edge so the caller's clamp turns it into a direction indicator.
=================
*/
static bool SCR_ProjectPoint(const vec3_t world, bool clamp_edge,
                             float *out_x, float *out_y, float *out_dist)
{
    vec3_t  dir;
    float   fwd, right, up, tx, ty;

    VectorSubtract(world, cl.refdef.vieworg, dir);
    *out_dist = VectorLength(dir);
    if (*out_dist < 1)
        return false;

    fwd   = DotProduct(dir, cl.v_forward);
    right = DotProduct(dir, cl.v_right);
    up    = DotProduct(dir, cl.v_up);

    if (fwd > 1) {
        tx = right / fwd / tanf(DEG2RAD(cl.refdef.fov_x) * 0.5f);
        ty = -up / fwd / tanf(DEG2RAD(cl.refdef.fov_y) * 0.5f);
    } else {
        float len;

        if (!clamp_edge)
            return false;       // behind us and nobody wants an arrow

        len = sqrtf(right * right + up * up);
        if (len < 0.001f)
            return false;
        tx = (right / len) * 100.0f;
        ty = (-up / len) * 100.0f;
    }

    *out_x = scr.hud_width / 2 + tx * (scr.hud_width / 2);
    *out_y = scr.hud_height / 2 + ty * (scr.hud_height / 2);
    return true;
}

/*
=================
SCR_DrawCompassPOI

The rerelease compass marker. cl.poi_* is set by TE_POI when the player uses
item_compass, and lasts until cl.poi_time.

The marker is a world point drawn in screen space: project it through the view
basis, and when it is behind you or off the edge, clamp it to the border so it
still reads as "the objective is that way". Distance in metres-ish (Quake units
/ 32) goes under it, which is what tells you whether you are getting closer.

Deliberately NOT a depth-tested 3D sprite: the objective is usually through a
wall, and the whole point is to see it anyway.
=================
*/
static void SCR_DrawCompassPOI(void)
{
    float   sx, sy, dist, alpha;
    int     w, h, margin;
    char    buf[16];

    alpha = CL_CompassFade(cl.poi_time);
    if (alpha <= 0)
        return;

    if (!cl.poi_pic)
        return;

    if (!SCR_ProjectPoint(cl.poi_origin, true, &sx, &sy, &dist))
        return;

    R_GetPicSize(&w, &h, cl.poi_pic);
    if (w <= 0 || h <= 0) {
        w = 16;
        h = 16;
    }

    margin = max(w, h);

    // clamp() is the in-place macro in shared.h, not a returning function
    clamp(sx, (float)margin, (float)(scr.hud_width - margin));
    clamp(sy, (float)margin, (float)(scr.hud_height - margin));

    // the marker pic (pics/friend) is a white triangle; the compass green is
    // what tells it apart from everything else on the HUD
    R_SetColor(POI_COLOR((int)(alpha * 255)));
    R_DrawStretchPic((int)sx - w / 2, (int)sy - h / 2, w, h, cl.poi_pic);
    R_ClearColor();
    R_SetAlpha(Cvar_ClampValue(scr_alpha, 0, 1));

    Q_snprintf(buf, sizeof(buf), "%d", (int)(dist / 32.0f));
    SCR_DrawString((int)sx - (int)strlen(buf) * CHAR_WIDTH / 2,
                   (int)sy + h / 2 + 2, UI_DROPSHADOW, buf);
}

/*
===============================================================================

RERELEASE HUD EXTRAS

cl_rerelease_hud turns on the rerelease's hit markers, directional damage
indicators, held key icons, low ammo warning and soonest-to-run-out powerup
timer. The client draws the first two; the game does the rest, reading the
cvar back out of the userinfo, and only sends the first two when it is on.

===============================================================================
*/


void SCR_ClearHudEvents(void)
{
    SCR_ClearCenterPrints();
    scr_q3frag.time_off = 0;
    rhud.marker_frame = 0;
    rhud.marker_time = 0;
    memset(rhud.ind, 0, sizeof(rhud.ind));
}

// TE_DAMAGE_INDICATOR: `dir` points from the source to the player. Hits from
// about the same direction refresh one indicator rather than stacking up.
void SCR_AddDamageIndicator(const vec3_t dir, int bits)
{
    vec3_t  from;
    int     i, best = 0;

    // which way Quake III's head kicks (hud_q3.c)
    SCR_Q3HudDamage(dir);

    if (!cl_rerelease_hud->integer)
        return;

    VectorNegate(dir, from);

    for (i = 0; i < MAX_SCR_DAMAGE_IND; i++) {
        if (!rhud.ind[i].time ||
            cls.realtime - rhud.ind[i].time >= DAMAGE_IND_HOLD + DAMAGE_IND_FADE) {
            rhud.ind[i].time = 0;
            continue;
        }
        if (DotProduct(rhud.ind[i].dir, from) > DAMAGE_IND_MERGE)
            break;
    }

    if (i == MAX_SCR_DAMAGE_IND) {
        // a free slot, else the oldest
        for (i = 0; i < MAX_SCR_DAMAGE_IND; i++) {
            if (!rhud.ind[i].time)
                break;
            if (rhud.ind[i].time < rhud.ind[best].time)
                best = i;
        }
        if (i == MAX_SCR_DAMAGE_IND)
            i = best;
        rhud.ind[i].bits = 0;
    }

    VectorCopy(from, rhud.ind[i].dir);
    rhud.ind[i].bits = (rhud.ind[i].bits & ~DI_DAMAGE_MASK) | bits;
    rhud.ind[i].time = cls.realtime;
}

// A thin bar for each recent source of damage, pointing in at the crosshair
// from a wide ring in the direction it came from (flat, ahead = up), solid at
// the inner end. Sized off the rerelease at 1080p (virtual 960x540). Red is
// health, white armor and green power armor, after the screen flashes they go
// with.
static void SCR_DrawDamageIndicators(void)
{
    vec3_t      yaw, forward, right;
    float       cx, cy, theta, alpha;
    unsigned    age;
    color_t     color;
    int         i, amount;

    if (!cl_rerelease_hud->integer || !rhud.damage_pic)
        return;

    VectorSet(yaw, 0, cl.refdef.viewangles[YAW], 0);
    AngleVectors(yaw, forward, right, NULL);

    cx = scr.hud_width * 0.5f;
    cy = scr.hud_height * 0.5f;

    for (i = 0; i < MAX_SCR_DAMAGE_IND; i++) {
        if (!rhud.ind[i].time)
            continue;

        age = cls.realtime - rhud.ind[i].time;
        if (age >= DAMAGE_IND_HOLD + DAMAGE_IND_FADE) {
            rhud.ind[i].time = 0;
            continue;
        }

        alpha = 1;
        if (age > DAMAGE_IND_HOLD)
            alpha = 1 - (float)(age - DAMAGE_IND_HOLD) / DAMAGE_IND_FADE;

        // the game sends a third of the damage, 1..31; 30 damage is full strength
        amount = rhud.ind[i].bits & DI_DAMAGE_MASK;
        alpha *= 0.5f + 0.5f * min(amount, 10) / 10.0f;

        if (rhud.ind[i].bits & DI_HEALTH)
            color.u32 = RHUD_RED;
        else if (rhud.ind[i].bits & DI_ARMOR)
            color.u32 = MakeColor(255, 255, 255, 255);
        else
            color.u32 = MakeColor(64, 255, 64, 255);

        theta = atan2f(DotProduct(rhud.ind[i].dir, right), DotProduct(rhud.ind[i].dir, forward));

        R_SetColor(color.u32);
        R_SetAlpha(alpha * Cvar_ClampValue(scr_alpha, 0, 1));
        // the pic fades in from its top edge, so upright at the top of the
        // ring its solid end faces the crosshair, and round from there
        R_DrawRotatedPic(cx + DAMAGE_IND_RADIUS * sinf(theta),
                         cy - DAMAGE_IND_RADIUS * cosf(theta),
                         DAMAGE_IND_WIDTH, DAMAGE_IND_LENGTH, theta, rhud.damage_pic);
    }

    R_ClearColor();
    R_SetAlpha(Cvar_ClampValue(scr_alpha, 0, 1));
}

// STAT_HIT_MARKER is nonzero in each frame the player did damage. Every such
// frame brings the marker back up and plays its sound. The pic is four white
// ticks with black edges in its corners; tinted red and drawn a little under
// its own size they match the rerelease at 1080p.
static void SCR_DrawHitMarker(void)
{
    color_t     color;
    unsigned    age;
    float       alpha;

    if (!cl_rerelease_hud->integer || !CL_GameOwnsExtraStats()) {
        rhud.marker_time = 0;
        return;
    }

    if (cl.frame.valid && cl.frame.number != rhud.marker_frame) {
        rhud.marker_frame = cl.frame.number;
        if (cl.frame.ps.stats[STAT_HIT_MARKER] > 0) {
            rhud.marker_time = cls.realtime;
            S_StartLocalSound("weapons/marker.wav");
        }
    }

    if (!rhud.marker_time || !rhud.marker_pic)
        return;

    age = cls.realtime - rhud.marker_time;
    if (age >= HIT_MARKER_HOLD + HIT_MARKER_FADE) {
        rhud.marker_time = 0;
        return;
    }

    alpha = 1;
    if (age > HIT_MARKER_HOLD)
        alpha = 1 - (float)(age - HIT_MARKER_HOLD) / HIT_MARKER_FADE;

    color.u32 = RHUD_RED;
    R_SetColor(color.u32);
    R_SetAlpha(alpha * Cvar_ClampValue(scr_alpha, 0, 1));
    R_DrawStretchPic((scr.hud_width - HIT_MARKER_SIZE) / 2, (scr.hud_height - HIT_MARKER_SIZE) / 2,
                     HIT_MARKER_SIZE, HIT_MARKER_SIZE, rhud.marker_pic);
    R_ClearColor();
    R_SetAlpha(Cvar_ClampValue(scr_alpha, 0, 1));
}

static void SCR_DrawCrosshair(void)
{
    int x, y;

    if (!scr_crosshair->integer)
        return;

    x = (scr.hud_width - scr.crosshair_width) / 2;
    y = (scr.hud_height - scr.crosshair_height) / 2;

    R_SetColor(scr.crosshair_color.u32);

    R_DrawStretchPic(x + ch_x->integer,
                     y + ch_y->integer,
                     scr.crosshair_width,
                     scr.crosshair_height,
                     scr.crosshair_pic);
}

// The status bar is a small layout program that is based on the stats array
static void SCR_DrawStats(void)
{
    scr_q3_bar_top = 0;

    if (scr_draw2d->integer <= 1)
        return;

    // Quake 1's own game: Quake's own status bar (sbar_q1.c)
    if (cl.q1vm[0]) {
        SCR_Q1DrawStatusBar(scr.hud_width, scr.hud_height);
        return;
    }

    // a Quake III character: Quake III's HUD (hud_q3.c), and the program for
    // the rest - the spectator line, CTF's - with its own pieces left out
    scr_q3_hud = SCR_Q3DrawHud(scr.hud_width, scr.hud_height,
                               Cvar_ClampValue(scr_alpha, 0, 1), &scr_q3_bar_top);
    SCR_ExecuteLayoutString(cl.configstrings[CS_STATUSBAR]);
    scr_q3_hud = 0;
}

/*
==============
SCR_DrawHealthBars

[rerelease] target_healthbar. The game packs both bars into one short in
STAT_HEALTH_BARS, a byte each - bit 7 says the bar is showing and bits 0-6 are
the health remaining out of 127 - and puts the boss's (already localized) name
in CS_HEALTH_BAR_NAME. Nothing about it is in the statusbar program, so it is
drawn here rather than as a layout token, and scr_health_bars gates it.
==============
*/
#define HEALTH_BAR_HEIGHT   4

static void SCR_DrawHealthBars(void)
{
    int     stat, i, shown;
    int     x, y, w;
    const char *name;

    if (!scr_health_bars->integer)
        return;
    if (scr_draw2d->integer <= 1)
        return;

    // slot 19 is CTF's team 1 caps, and mods put their own values there
    if (!CL_GameOwnsExtraStats())
        return;

    stat = cl.frame.ps.stats[STAT_HEALTH_BARS];
    if (!stat)
        return;

    // nothing to draw unless at least one bar is flagged active
    shown = 0;
    for (i = 0; i < MAX_HEALTH_BARS; i++)
        if ((stat >> (i * 8)) & 0x80)
            shown++;
    if (!shown)
        return;

    w = scr.hud_width / 2;
    x = (scr.hud_width - w) / 2;
    y = scr.hud_height / 8;

    name = cl.configstrings[CS_HEALTH_BAR_NAME];
    if (name[0]) {
        SCR_DrawString(scr.hud_width / 2, y, UI_CENTER, name);
        y += CHAR_HEIGHT + 2;
    }

    for (i = 0; i < MAX_HEALTH_BARS; i++) {
        int  bar = (stat >> (i * 8)) & 0xff;
        int  filled;

        if (!(bar & 0x80))
            continue;

        filled = ((bar & 0x7f) * w) / 127;

        // one pixel of black around the whole bar, then red for what is left
        // and grey for what has been taken off
        R_DrawFill32(x - 1, y - 1, w + 2, HEALTH_BAR_HEIGHT + 2, U32_BLACK);
        if (filled > 0)
            R_DrawFill32(x, y, filled, HEALTH_BAR_HEIGHT, U32_RED);
        if (filled < w)
            R_DrawFill32(x + filled, y, w - filled, HEALTH_BAR_HEIGHT,
                         MakeColor(80, 80, 80, 255));

        y += HEALTH_BAR_HEIGHT * 3;
    }
}

static void SCR_DrawLayout(void)
{
    if (scr_draw2d->integer == 3 && !Key_IsDown(K_F1))
        return;     // turn off for GTV

    if (cls.demo.playback && Key_IsDown(K_F1))
        goto draw;

    if (!(cl.frame.ps.stats[STAT_LAYOUTS] & 1))
        return;

draw:
    SCR_ExecuteLayoutString(cl.layout);
}

static void SCR_Draw2D(void)
{
	if (scr_draw2d->integer <= 0)
		return;     // turn off for screenshots

	if (cls.key_dest & KEY_MENU)
		return;

	if (CL_LevelshotActive())
		return;     // a map thumbnail being taken (levelshot.c)

	R_SetAlphaScale(scr.hud_alpha);

    R_SetScale(scr.hud_scale);

    scr.hud_height *= scr.hud_scale;
    scr.hud_width *= scr.hud_scale;

    // Doom 3's game draws its own 2D over its view - HUD, crosshair, PDA
    // (doom3.c); the crosshair has its own color and alpha
    if (!CL_D3_DrawScreen(scr.hud_width, scr.hud_height))
        SCR_DrawCrosshair();

    // photo mode over the Quake III podium (ui/q3sp.c): nothing but photo mode's
    // own text, which the renderer draws - and the crosshair, to aim the mat and
    // light tools by, gone with the rest of the HUD once the photo has settled
    if (UI_SP_PodiumPhoto()) {
        R_SetScale(1.0f);
        R_SetAlphaScale(1.0f);
        return;
    }

    // the rest of 2D elements share common alpha
    R_ClearColor();
    R_SetAlpha(Cvar_ClampValue(scr_alpha, 0, 1));

    // Doom 3's game (doom3.c) is not Quake II's: none of its HUD
    if (CL_D3_Active())
        goto d3_game;

    SCR_DrawDamageIndicators();

    SCR_DrawHitMarker();

    SCR_DrawStats();

    SCR_DrawCompassPOI();

    SCR_DrawHealthBars();

    SCR_DrawLayout();

    SCR_DrawInventory();

    SCR_DrawItemWheel();

    SCR_DrawWeaponBar();

    SCR_DrawCenterString();

    SCR_DrawQ3Frag();

d3_game:
    SCR_DrawNet();

    SCR_DrawObjects();

	SCR_DrawFPS();

    SCR_DrawChatHUD();

    SCR_DrawTurtle();

    SCR_DrawPause();

    // the Quake III campaign's reward medals (ui/q3sp.c)
    UI_SP_DrawHUD();

    // debug stats have no alpha
    R_ClearColor();

#if USE_DEBUG
    SCR_DrawDebugStats();
    SCR_DrawDebugPmove();
#endif

    // 'flow edit's panel and cursor (flowedit.c), over everything
    CL_FlowEditDraw();

    R_SetScale(1.0f);
	R_SetAlphaScale(1.0f);
}

static void SCR_DrawActive(void)
{
    // if full screen menu is up, do nothing at all
    if (!UI_IsTransparent())
        return;

    // Doom 3's loading screen while its game loads a map, and while Quake II
    // loads it after (doom3.c CL_D3_DrawLoading; Matt, 2026-11-29: "can we
    // show the inbetween level load screens") - and while the world warms up
    // under it, drawn below with the screen over it (LOADING WARM-UP)
    const bool d3_warm = CL_D3_LoadingWarm();
    if (!d3_warm && CL_D3_DrawLoading(r_config.width, r_config.height))
        return;

    // draw black background if not active
    if (cls.state < ca_active) {
        R_DrawFill8(0, 0, r_config.width, r_config.height, 0);
        return;
    }

    if (cls.state == ca_cinematic) {
        if (cl.image_precache[0]) 
        {
            // scale the image to touch the screen from inside, keeping the aspect ratio

            image_t* image = IMG_ForHandle(cl.image_precache[0]);

            // a RoQ is shown 4:3 whatever its size (cin.c)
            float aspect = SCR_CinematicAspect();
            if (aspect <= 0)
                aspect = (float)image->width / (float)image->height;

            // the picture's height on the screen
            float zoom = min((float)r_config.width / aspect, (float)r_config.height);

            int w = min((int)(zoom * aspect + 0.5f), r_config.width);
            int h = min((int)(zoom + 0.5f), r_config.height);
            int x = (r_config.width - w) / 2;
            int y = (r_config.height - h) / 2;

            R_DrawFill8(0, 0, r_config.width, r_config.height, 0);
            R_DrawStretchPic(x, y, w, h, cl.image_precache[0]);
        }
        return;
    }

    // Doom 3's game has not drawn this map yet - it loads it in the engine's
    // first frame, seconds with the window held - or not its 2D over it (the
    // fade to black a map may start under): black, not Quake II's own view of
    // the start (Matt, 2026-11-28: "you see an area somewhere in the map
    // before it switches to the intro cut scene")
    // ...unless a picture of a view is being drawn (doom3.c, an objective's
    // camera shot): its view is drawn, under the same black
    const bool d3_shot_covers = CL_D3_ShotCovers();
    if (CL_D3_Waiting() && !d3_shot_covers) {
        R_DrawFill8(0, 0, r_config.width, r_config.height, 0);
        return;
    }

    // start with full screen HUD
    scr.hud_height = r_config.height;
    scr.hud_width = r_config.width;

    SCR_DrawDemo();

    SCR_CalcVrect();

    // clear any dirty part of the background
    SCR_TileClear();

    // draw 3D game view
    V_RenderView();

    if (d3_shot_covers) {
        R_DrawFill8(0, 0, r_config.width, r_config.height, 0);
        return;
    }

    // Doom 3's loading screen over the world it lets the renderer warm up,
    // until it goes (doom3.c LOADING WARM-UP)
    if (d3_warm && CL_D3_DrawLoading(r_config.width, r_config.height))
        return;

    // draw all 2D elements
    SCR_Draw2D();
}

//=======================================================

/*
==================
SCR_UpdateScreen

This is called every frame, and can also be called explicitly to flush
text to the screen.
==================
*/
void SCR_UpdateScreen(void)
{
    static int recursive;

    // Ahead of every early-out below.  A loading plaque or a disabled screen
    // is exactly when the wheel most needs to notice it has lost the game it
    // was open over: left active, it would hold the blur and the slowdown on
    // through the load.
    SCR_ItemWheelThink();

    if (!scr.initialized) {
        return;             // not initialized yet
    }

    // if the screen is disabled (loading plaque is up), do nothing at all
    if (cls.disable_screen) {
        unsigned delta = Sys_Milliseconds() - cls.disable_screen;

        if (delta < 120 * 1000) {
            return;
        }

        cls.disable_screen = 0;
        Com_Printf("Loading plaque timed out.\n");
    }

    if (recursive > 1) {
        Com_Error(ERR_FATAL, "%s: recursively called", __func__);
    }

    recursive++;

    SCR_WeaponBarThink();

    {
        CPUPROF_BEGIN(R_BEGIN);
        R_BeginFrame();
        CPUPROF_END(R_BEGIN);
    }

    /* The 2D between the frame's begin and end - the HUD, the menus, the console,
       the profiler's own overlay - as the "hud" section (11-14: it was in "other",
       which a capture showed at 5.7 ms). The view's two sections are inside
       SCR_DrawActive, so they come out of it. */
    const uint64_t hud_t0 = Sys_Microseconds();
    const uint64_t hud_view0 = cpuprof_us[CPUPROF_VIEW_PREP] + cpuprof_us[CPUPROF_R_RENDER];

    // do 3D refresh drawing
    SCR_DrawActive();

    // draw main menu
    UI_Draw(cls.realtime);

    // draw console - a levelshot leaves out its notify lines (levelshot.c)
    if (!CL_LevelshotActive() || (cls.key_dest & KEY_CONSOLE))
        Con_DrawConsole();

    // draw loading plaque
    SCR_DrawLoading();

    {
        const uint64_t span = Sys_Microseconds() - hud_t0;
        const uint64_t view = cpuprof_us[CPUPROF_VIEW_PREP] + cpuprof_us[CPUPROF_R_RENDER] - hud_view0;
        cpuprof_us[CPUPROF_HUD] += span > view ? span - view : 0;
    }

    {
        CPUPROF_BEGIN(R_END);
        R_EndFrame();
        CPUPROF_END(R_END);
    }

    // the first frame of a map load that drew the world (V_RenderView): its line
    if (cl_load_world_drawn) {
        cl_load_world_drawn = false;
        Com_LoadFinish("first world frame");
    }

    recursive--;
}

qhandle_t SCR_GetFont(void)
{
	return scr.font_pic;
}

void SCR_SetHudAlpha(float alpha)
{
	scr.hud_alpha = alpha;
}
