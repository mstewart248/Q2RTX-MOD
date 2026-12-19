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

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

/*
THE ARCADE CABINET (d3_arcade). Matt, 2026-12-08: "in Doom3 in the Mars base
cafeteria there is a video arcade machine you can interact with. Its called
turbo turkey puncher ... I want an option to implement Quake1 and Quake2 in
that arcade machine. While you are not playing it should play Quake1 and
Quake2 (no expansion) stock demos. ... It should render the Quake1 or Quake2
software render to a texture. All your keyboard and mouse keys should work
the game until you hit escape then it should go back to looping the demos."
Then: "it will just start you at the Quake1 start or Quake2 base1 map when you
select a game", "the option in the menu should be stock turbo turkey puncher,
quake1 or quake 2", "You don't have to implement both at once".

The machine is func_static_4311 in mars_city1 (arcade_machine.lwo, its "gui"
guis/marscity/sttp.gui, Super Turbo Turkey Puncher 3). With d3_arcade 1 its
screen shows Quake, with 2 Quake II, instead: a second Q2RTX, this same exe,
started with
"+set arcade_child <name>" and drawing with the software renderer (vid_rtx 2)
into memory shared with us - no window. Quake II's client, server and game are
one of each per process (cl, sv, ge), and this process is already running the
map Doom 3 plays on, so the cabinet's game cannot be in here.

  - It starts once mars_city1's first view is up and goes when the map, the
    game or the setting does. Closing our job object ends it, so it cannot
    outlive us; it also quits by itself when we are gone (CL_ArcadeChildEvents).
  - Its frames are 640 x 480, the GUI's drawing area (D3_GUI_WIDTH x
    D3_GUI_HEIGHT), handed to doom3.c's GUI SCREENS in place of the engine's
    picture of sttp.gui (CL_Arcade_Picture). Until the first one comes - or
    if it fails to start - the machine shows Doom 3's own.
  - Between plays it loops its game's own demos - Quake II's demo1 and demo2,
    Quake's id1 demo1 to demo3 (common.c's attract loop in its arcade form: no
    logo, no add-ons' demos), heard as the
    machine's own music was: full within a metre of its screen, nothing past
    ten (d3_arcade_demo_sound; Matt, 2026-12-09: "can we just have the quake2
    demo sounds while not playing"). Doom 3's own music and voice for the
    machine are off meanwhile (doom3.c, the engine's d3e_arcade).
  - Exactly 60 frames a second while it may be seen (CL_ArcadeChildPresent),
    with no frame counter or console lines over it (Matt, 2026-12-09).
  - Clicking its screen - the attack button, aimed at it within Doom 3's reach
    (CL_D3_ArcadeAimed) - starts Quake II at base1, Quake at start (id1's
    campaign, its own QuakeC: the menu's "quake"); from then every key and the
    mouse are its own, until Escape takes them back and the demos loop again.
  - It never writes a config (CL_WriteConfig), saves its levels apart
    (sv_savedir arcade_save), logs to logs/arcade.log, and shows no message
    boxes (sys_no_dialogs).

Quake (Matt, 2026-12-09: "lets implement Quake1 on the arcade machine")
draws with Quake's own scrolling sky (sw/sky.c QUAKE 1'S SKY). Offered only
with Quake's data (fs_quake1_id1).

BOTH (d3_arcade 3; Matt, 2026-12-09: "If they have the option set to play
both ... have a menu option when you start playing to choose quake1 or
quake2. And the stock Quake1 and Quake2 demos can just play randomly when you
are not playing"): one machine loops Quake's demos and Quake II's, shuffled;
a click asks which to play (q2rtx.menu arcade_pick, child_play). Each map
draws in its own game's palette at 8 bits (sw_quake1_palette 2). Without
Quake's data it is Quake II's machine. THE MARQUEE over the screen shows the
chosen games' emblems on black (refresh.h R_D3Marquee, CL_Arcade_Games).

ITS COLOURS (d3_arcade_8bit; Matt, 2026-12-09: "Quake2 on the arcade is using
the 8 bit software renderer and Quake 1 is using the 32 ... Can we just make
it an option"): 1 the software renderer's 8-bit view, as both games looked -
Quake in Quake's own palette and light rows (sw_quake1_palette, sw/image.c
QUAKE'S OWN PALETTE), not Quake II's, which remapped its colours; 0 its
32-bit colour. The child starts again when it changes.

Windows only: the process and the shared memory are Win32's (no other build
offers the setting, d3_arcade_available).
*/

#include "client.h"
#include "client/video.h"
#include "system/system.h"

#define ARCADE_WIDTH        640         // D3_GUI_WIDTH x D3_GUI_HEIGHT (refresh.h)
#define ARCADE_HEIGHT       480
#define ARCADE_QUAKE        1           // d3_arcade's games; 0 Doom 3's own
#define ARCADE_QUAKE2       2
#define ARCADE_BOTH         3           // Quake's demos and Quake II's; the player picks one to play

#if defined(_WIN32) && REF_SOFT

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/*
THE SHARED MEMORY: one block, made by the host, named on the child's command
line. The host writes the events (a ring it alone fills and the child alone
empties) and adds the mouse into two counters the child empties; the child
writes its frames into three buffers - the one it fills is never the newest
finished one (front) nor the one the host is copying (reading), so neither
side waits for the other.
*/
#define ARCADE_MAGIC        0x51524341  // "ACRQ"
#define ARCADE_VERSION      1
#define ARCADE_RING         1024        // a power of 2

enum {
    ARCADE_EV_KEY = 1,      // key, down: a key of ours
    ARCADE_EV_PLAY,         // the player took the cabinet: start the game
    ARCADE_EV_DEMOS,        // and left it: back to the demos
    ARCADE_EV_WATCHED,      // down: 1 someone may be looking (in view lately, or played)
    ARCADE_EV_VOLUME        // key 0 s_volume, 1 ogg_volume: value
};

typedef struct {
    int             type;
    int             key, down;
    float           value;
} arcade_event_t;

typedef struct {
    uint32_t        magic, version;
    uint32_t        host_pid;
    uint32_t        game;               // ARCADE_QUAKE, ARCADE_QUAKE2
    volatile LONG   in_head, in_tail;
    arcade_event_t  in[ARCADE_RING];
    volatile LONG   mouse_dx, mouse_dy;
    volatile LONG   frame_seq;          // frames finished
    volatile LONG   front;              // the newest finished buffer, -1 none yet
    volatile LONG   reading;            // the buffer the host is copying, -1 none
    uint32_t        pixels[3][ARCADE_WIDTH * ARCADE_HEIGHT];   // RGBA, top row first
} arcade_shm_t;

static LONG arcade_load(volatile LONG *p)
{
    return InterlockedCompareExchange(p, 0, 0);
}

/*
===============================================================================

THE HOST: Doom 3's side

===============================================================================
*/

static cvar_t   *d3_arcade;             // 0 Doom 3's own game, 1 Quake, 2 Quake II
static cvar_t   *d3_arcade_demo_sound;  // its sound while it loops its demos, 0..1 of ours, near the machine
static cvar_t   *d3_arcade_8bit;        // 1 the 8-bit view (each game in its own palette), 0 32-bit colour

// the game the setting chooses for the machine: Quake only with its data
static int arcade_chosen(void)
{
    if (!d3_arcade)
        return 0;
    if (d3_arcade->integer == ARCADE_QUAKE2)
        return ARCADE_QUAKE2;
    if (d3_arcade->integer == ARCADE_QUAKE && Cvar_VariableInteger("fs_quake1_id1"))
        return ARCADE_QUAKE;
    // both: Quake II's alone without Quake's data (Matt, 2026-12-09: "Everyone
    // will have Quake2 to run this port. it will just be a matter if they have
    // Quake1 or not")
    if (d3_arcade->integer == ARCADE_BOTH)
        return Cvar_VariableInteger("fs_quake1_id1") ? ARCADE_BOTH : ARCADE_QUAKE2;
    return 0;
}

// ITS COLOURS: 1 the 8-bit view, 0 32-bit colour
static int arcade_8bit(void)
{
    return d3_arcade_8bit ? Cvar_ClampInteger(d3_arcade_8bit, 0, 1) : 1;
}

static const char *arcade_name(int game)
{
    return game == ARCADE_QUAKE ? "Quake" : game == ARCADE_BOTH ? "Quake and Quake II" : "Quake II";
}

static struct {
    int             game;               // what the child runs, 0 none
    int             bits8;              // the d3_arcade_8bit it was started with
    HANDLE          process, job, mapping;
    arcade_shm_t    *shm;
    int             failed;             // the game whose child failed or died: not again until the setting changes
    unsigned        count;              // children started, for their names

    LONG            frame_seq;          // the child's frame last taken
    byte            *rgba;              // it, for the machine's screen
    int             serial;
    bool            have_frame;

    bool            playing;            // the player has the cabinet
    byte            held[256];          // its keys down, to let go of when the player leaves it
    unsigned        seen_time;          // Sys_Milliseconds the screen was last in view
    int             watched;            // as last told, -1 not yet
    float           volume[2];          // s_volume, ogg_volume as last told, -1 not yet
} arc;

static void arcade_send(int type, int key, int down, float value)
{
    arcade_shm_t *s = arc.shm;
    if (!s)
        return;
    const LONG head = s->in_head;       // only we write it
    if (head - arcade_load(&s->in_tail) >= ARCADE_RING)
        return;                         // full (it has stalled): dropped
    arcade_event_t *e = &s->in[head & (ARCADE_RING - 1)];
    e->type = type;
    e->key = key;
    e->down = down;
    e->value = value;
    InterlockedExchange(&s->in_head, head + 1);
}

// let go of every key it holds
static void arcade_release_keys(void)
{
    for (int k = 0; k < 256; k++) {
        if (arc.held[k]) {
            arcade_send(ARCADE_EV_KEY, k, 0, 0);
            arc.held[k] = 0;
        }
    }
}

static void arcade_stop(void)
{
    if (arc.process) {
        // nothing of its own to keep: it never writes a config or a save of ours
        TerminateProcess(arc.process, 0);
        CloseHandle(arc.process);
    }
    if (arc.job)
        CloseHandle(arc.job);
    if (arc.shm)
        UnmapViewOfFile(arc.shm);
    if (arc.mapping)
        CloseHandle(arc.mapping);
    arc.process = arc.job = arc.mapping = NULL;
    arc.shm = NULL;
    arc.game = 0;
    arc.have_frame = false;
    arc.playing = false;
    memset(arc.held, 0, sizeof(arc.held));
    arc.watched = -1;
    arc.volume[0] = arc.volume[1] = -1;
}

// a path for its command line, which splits at spaces whatever the quotes
// (system.c Sys_ParseCommandLine): its short form if it has any
static bool arcade_arg_path(const char *in, char *out, size_t size)
{
    if (!strchr(in, ' '))
        return Q_strlcpy(out, in, size) < size;
    DWORD n = GetShortPathNameA(in, out, (DWORD)size);
    return n && n < size && !strchr(out, ' ');
}

static bool arcade_same_dir(const char *a, const char *b)
{
    char x[MAX_OSPATH], y[MAX_OSPATH];
    Q_strlcpy(x, a, sizeof(x));
    Q_strlcpy(y, b, sizeof(y));
    for (char *s = x; *s; s++)
        if (*s == '\\') *s = '/';
    for (char *s = y; *s; s++)
        if (*s == '\\') *s = '/';
    size_t n;
    while ((n = strlen(x)) > 1 && x[n - 1] == '/') x[n - 1] = 0;
    while ((n = strlen(y)) > 1 && y[n - 1] == '/') y[n - 1] = 0;
    return !Q_stricmp(x, y);
}

static bool arcade_start(int game)
{
    char name[64], exe[MAX_OSPATH], exedir[MAX_OSPATH], path[MAX_OSPATH];
    char cmd[2048];
    const int bits8 = arcade_8bit();

    DWORD n = GetModuleFileNameA(NULL, exe, sizeof(exe));
    if (!n || n >= sizeof(exe)) {
        Com_WPrintf("Arcade machine: can't find our own exe\n");
        return false;
    }
    Q_strlcpy(exedir, exe, sizeof(exedir));
    char *slash = strrchr(exedir, '\\');
    if (slash)
        *slash = 0;

    // the shared memory, zeroed by the system
    Q_snprintf(name, sizeof(name), "Local\\q2rtx_arcade_%lu_%u", GetCurrentProcessId(), ++arc.count);
    arc.mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(arcade_shm_t), name);
    if (!arc.mapping) {
        Com_WPrintf("Arcade machine: no shared memory (%lu)\n", GetLastError());
        arcade_stop();
        return false;
    }
    arc.shm = MapViewOfFile(arc.mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(arcade_shm_t));
    if (!arc.shm) {
        Com_WPrintf("Arcade machine: can't map its shared memory (%lu)\n", GetLastError());
        arcade_stop();
        return false;
    }
    arc.shm->magic = ARCADE_MAGIC;
    arc.shm->version = ARCADE_VERSION;
    arc.shm->host_pid = GetCurrentProcessId();
    arc.shm->game = game;
    arc.shm->front = -1;
    arc.shm->reading = -1;

    /* Its command line: + commands, applied again after its configs (common.c
       Com_AddEarlyCommands), so they win over the player's own - whose binds,
       mouse and the rest it keeps. Quiet until we say how loud (the volume
       events below); 8-bit or 32-bit colour (ITS COLOURS above), Quake's 8-bit
       in Quake's own palette; few threads, 60 frames a second
       (r_maxfps 0: CL_ArcadeChildPresent paces them), no frame counter or
       console lines over its picture, no Steam Audio: it shares the CPU with
       Doom 3. */
    size_t len = Q_snprintf(cmd, sizeof(cmd),
        "\"%s\" +set arcade_child %s"
        " +set vid_rtx 2 +set vid_fullscreen 0 +set sw_8bit %d +set sw_quake1_palette %d"
        " +set sw_scale 1 +set sw_fog 0 +set sw_glowmaps 0"
        " +set sw_threads 2 +set cl_async 1 +set cl_maxfps 62 +set r_maxfps 0 +set scr_fps 0 +set con_notifylines 0"
        " +set s_volume 0 +set ogg_volume 0 +set s_steamaudio 0"
        " +set logfile 1 +set logfile_name arcade +set sv_savedir arcade_save +set developer 0",
        exe, name, bits8, !bits8 ? 0 : game == ARCADE_QUAKE ? 1 : game == ARCADE_BOTH ? 2 : 0);
    // both games: each map in its own game's palette (sw/image.c R_PaletteForMap8,
    // the 2 above), their demos in a random order (common.c, no opener first;
    // Matt, 2026-12-09: "the stock Quake1 and Quake2 demos can just play randomly")
    if (game == ARCADE_BOTH)
        len += Q_snprintf(cmd + len, sizeof(cmd) - len, " +set cl_attract_random 1");
    // our directories, where they aren't its own already (it starts in its
    // exe's folder, as we did: system.c fix_current_directory)
    if (sys_basedir && sys_basedir->string[0] && !arcade_same_dir(sys_basedir->string, exedir)) {
        if (!arcade_arg_path(sys_basedir->string, path, sizeof(path))) {
            Com_WPrintf("Arcade machine: basedir \"%s\" has spaces and no short name\n", sys_basedir->string);
            arcade_stop();
            return false;
        }
        len += Q_snprintf(cmd + len, sizeof(cmd) - len, " +set basedir %s", path);
    }
    if (sys_homedir && sys_homedir->string[0]) {
        if (!arcade_arg_path(sys_homedir->string, path, sizeof(path))) {
            Com_WPrintf("Arcade machine: homedir \"%s\" has spaces and no short name\n", sys_homedir->string);
            arcade_stop();
            return false;
        }
        len += Q_snprintf(cmd + len, sizeof(cmd) - len, " +set homedir %s", path);
    }
    // the original game too, by name: without +game a client starts in the
    // rerelease when it is installed (files.c FS_Init)
    const char *gamedir = Cvar_VariableString("game");
    if (!gamedir[0])
        gamedir = BASEGAME;
    if (!strchr(gamedir, ' '))
        len += Q_snprintf(cmd + len, sizeof(cmd) - len, " +set game %s", gamedir);
    if (len >= sizeof(cmd)) {
        Com_WPrintf("Arcade machine: command line too long\n");
        arcade_stop();
        return false;
    }

    // started held, put in our job (which ends it when we close the job or
    // die), then let go
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessA(exe, cmd, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                        NULL, NULL, &si, &pi)) {
        Com_WPrintf("Arcade machine: couldn't start %s (%lu)\n", exe, GetLastError());
        arcade_stop();
        return false;
    }
    arc.process = pi.hProcess;
    arc.job = CreateJobObjectA(NULL, NULL);
    if (arc.job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
        memset(&li, 0, sizeof(li));
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(arc.job, JobObjectExtendedLimitInformation, &li, sizeof(li)) ||
            !AssignProcessToJobObject(arc.job, pi.hProcess)) {
            CloseHandle(arc.job);
            arc.job = NULL;     // it still quits when it sees we are gone
        }
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    arc.game = game;
    arc.bits8 = bits8;
    arc.frame_seq = 0;
    arc.have_frame = false;
    arc.playing = false;
    arc.watched = -1;
    arc.volume[0] = arc.volume[1] = -1;
    Com_Printf("Arcade machine: %s started (process %lu)\n", arcade_name(game), pi.dwProcessId);
    return true;
}

// its newest frame, if one came since the last
static void arcade_take_frame(void)
{
    arcade_shm_t *s = arc.shm;
    const LONG seq = arcade_load(&s->frame_seq);
    if (seq == arc.frame_seq)
        return;

    // say which buffer we copy, then make sure it is still the newest: a
    // newer one finished in between would have let the child pick ours
    LONG f;
    for (int tries = 0;; tries++) {
        f = arcade_load(&s->front);
        InterlockedExchange(&s->reading, f);
        if (arcade_load(&s->front) == f)
            break;
        if (tries == 8) {
            InterlockedExchange(&s->reading, -1);
            return;     // try again next frame
        }
    }
    if (f >= 0 && f < 3) {
        if (!arc.rgba)
            arc.rgba = Z_Malloc(ARCADE_WIDTH * ARCADE_HEIGHT * 4);
        memcpy(arc.rgba, s->pixels[f], ARCADE_WIDTH * ARCADE_HEIGHT * 4);
        arc.serial++;
        arc.have_frame = true;
    }
    InterlockedExchange(&s->reading, -1);
    arc.frame_seq = seq;
}

/* its sound: ours while played; under the demos d3_arcade_demo_sound of it,
   as near the machine as Doom 3's own music for it was heard - the speaker at
   it (mars_city1 speaker_95, s_mindistance 1, s_maxdistance 10: metres, 39
   and 394 units): all of it within the first, nothing past the second,
   straight between. Nothing before its screen has been seen on this map (no
   place for it yet) */
#define ARCADE_HEARD_FULL   39.4f
#define ARCADE_HEARD_NONE   394.0f

static float arcade_heard(void)
{
    const float d = CL_D3_ArcadeDistance();
    if (d < 0 || d >= ARCADE_HEARD_NONE)
        return 0;
    if (d <= ARCADE_HEARD_FULL)
        return 1;
    return 1 - (d - ARCADE_HEARD_FULL) / (ARCADE_HEARD_NONE - ARCADE_HEARD_FULL);
}

static void arcade_volume(void)
{
    static cvar_t *s_volume_var, *ogg_volume_var;
    if (!s_volume_var)
        s_volume_var = Cvar_FindVar("s_volume");
    if (!ogg_volume_var)
        ogg_volume_var = Cvar_FindVar("ogg_volume");

    const float f = arc.playing ? 1.0f : Cvar_ClampValue(d3_arcade_demo_sound, 0, 1) * arcade_heard();
    // in fiftieths: not a message a frame while the player walks
    const float want[2] = {
        Q_rint((s_volume_var ? s_volume_var->value * f : 0) * 50) / 50.0f,
        Q_rint((ogg_volume_var ? ogg_volume_var->value * f : 0) * 50) / 50.0f
    };
    for (int i = 0; i < 2; i++) {
        if (want[i] != arc.volume[i]) {
            arc.volume[i] = want[i];
            arcade_send(ARCADE_EV_VOLUME, i, 0, want[i]);
        }
    }
}

static void arcade_enter(void)
{
    // what this side holds is let go of here (keys.c sends the ups, Doom 3's
    // too): from now on the ups would be the cabinet's
    Key_ClearStates();
    CL_D3_ReleaseKeys();
    arc.playing = true;
    memset(arc.held, 0, sizeof(arc.held));
    SetPriorityClass(arc.process, NORMAL_PRIORITY_CLASS);
    arcade_send(ARCADE_EV_PLAY, 0, 0, 0);
    arcade_volume();
    Com_DPrintf("Arcade machine: played\n");
}

static void arcade_leave(void)
{
    if (!arc.playing)
        return;
    arcade_release_keys();
    arc.playing = false;
    arcade_send(ARCADE_EV_DEMOS, 0, 0, 0);
    SetPriorityClass(arc.process, BELOW_NORMAL_PRIORITY_CLASS);
    arcade_volume();
    Com_DPrintf("Arcade machine: left\n");
}

void CL_Arcade_Frame(void)
{
    int want = CL_D3_ArcadeMap() ? arcade_chosen() : 0;
    if (arc.failed && arc.failed != want)
        arc.failed = 0; // the setting changed: it may try again
    if (arc.game && arcade_8bit() != arc.bits8) {
        arcade_stop();  // ITS COLOURS changed: started again in them
        arc.failed = 0;
    }
    if (want != arc.game) {
        arcade_stop();
        if (want && want != arc.failed && !arcade_start(want))
            arc.failed = want;
    }
    if (!arc.game)
        return;

    if (WaitForSingleObject(arc.process, 0) == WAIT_OBJECT_0) {
        DWORD code = 0;
        GetExitCodeProcess(arc.process, &code);
        Com_WPrintf("Arcade machine: its %s quit (exit code %lu); see logs/arcade.log\n", arcade_name(arc.game), code);
        arc.failed = arc.game;
        arcade_stop();
        return;
    }

    // our menu or console took the keys (neither opens from a key while it is
    // played - a "menu" command could): never be left holding them. Not a
    // pause or the window losing focus: the keys come back to it after
    if (arc.playing && cls.key_dest != KEY_GAME)
        arcade_leave();

    // someone may be looking: full speed; else it draws a few frames a second
    const int watched = arc.playing || Sys_Milliseconds() - arc.seen_time < 1000;
    if (watched != arc.watched) {
        arc.watched = watched;
        arcade_send(ARCADE_EV_WATCHED, 0, watched, 0);
    }
    arcade_volume();
    arcade_take_frame();
}

/*
doom3.c GUI SCREENS, for the arcade machine's screen as the engine drew it this
frame: true and its picture (ARCADE_WIDTH x ARCADE_HEIGHT RGBA) and serial in
place of the engine's, while the cabinet's game is up and has drawn.
*/
bool CL_Arcade_Picture(const byte **rgba, int *serial)
{
    arc.seen_time = Sys_Milliseconds();
    if (!arc.game || !arc.have_frame)
        return false;
    *rgba = arc.rgba;
    *serial = arc.serial;
    return true;
}

/*
A key (keys.c Key_Event, before anything else takes it). While the cabinet is
played every key is its game's - the console key, Pause, the screenshot key -
but Escape, which gives them back. Otherwise the attack button aimed at its
screen (mouse 1, or the pad's right trigger) takes it; nothing of that click
goes to Doom 3.
*/
bool CL_Arcade_KeyEvent(unsigned key, bool down)
{
    if (!arc.game)
        return false;

    if (arc.playing) {
        if (key == K_ESCAPE) {
            if (down)
                arcade_leave();
            return true;
        }
        key &= 255;
        if (down)
            arc.held[key] = 1;
        else
            arc.held[key] = 0;
        arcade_send(ARCADE_EV_KEY, key, down, 0);
        return true;
    }

    if (!down || (key != K_MOUSE1 && key != K_PAD_RTRIGGER) || !arc.have_frame)
        return false;
    if (!CL_D3_HasInput() || !CL_D3_ArcadeAimed())
        return false;
    arcade_enter();
    return true;
}

// The mouse while it is played (input.c CL_MouseMove): raw counts - its game
// applies its own sensitivity, the player's
bool CL_Arcade_MouseMove(int dx, int dy)
{
    if (!arc.playing)
        return false;
    if (dx)
        InterlockedExchangeAdd(&arc.shm->mouse_dx, dx);
    if (dy)
        InterlockedExchangeAdd(&arc.shm->mouse_dy, dy);
    return true;
}

/*
doom3.c: Doom 3's own sounds for the machine - the music at it and its
screen's voice - off (the engine's d3e_arcade) while a Quake game is chosen
for it (Matt, 2026-12-09: "Can we not play the super turbo turkey puncher
music if a quake game is selected"): chosen, whether or not its game is up.
*/
bool CL_Arcade_Quiet(void)
{
    return arcade_chosen() != 0;
}

/*
doom3.c: the player has the cabinet - its game has the keyboard and mouse - so
Doom 3's crosshair is off over its screen (the engine's d3e_arcadePlay; Matt,
2026-12-09: "Can we hide the doom cross hair while playing the arcade").
*/
bool CL_Arcade_Playing(void)
{
    return arc.playing;
}

static void child_play_f(void);

void CL_Arcade_Init(void)
{
    d3_arcade = Cvar_Get("d3_arcade", "0", CVAR_ARCHIVE);
    d3_arcade_demo_sound = Cvar_Get("d3_arcade_demo_sound", "1", CVAR_ARCHIVE);
    d3_arcade_8bit = Cvar_Get("d3_arcade_8bit", "1", CVAR_ARCHIVE);
    Cvar_FullSet("d3_arcade_available", "1", CVAR_ROM, FROM_CODE);
    Cmd_AddCommand("arcade_play", child_play_f);    // the machine's own (child_play), playing both
    arc.watched = -1;
    arc.volume[0] = arc.volume[1] = -1;
}

/*
doom3.c THE ARCADE MACHINE'S MARQUEE (refresh.h R_D3Marquee): the games the
sign over the cabinet shows - 1 Quake, 2 Quake II, 3 both - 0 its own.
*/
int CL_Arcade_Games(void)
{
    return arcade_chosen();
}

void CL_Arcade_Shutdown(void)
{
    arcade_stop();
    Z_Free(arc.rgba);
    arc.rgba = NULL;
    arc.have_frame = false;
}

/*
===============================================================================

THE CHILD: the cabinet's Quake II

===============================================================================
*/

static struct {
    int             looked;             // 0 not yet, 1 done
    int             game;               // ARCADE_QUAKE, ARCADE_QUAKE2; 0 not a child
    HANDLE          mapping, host;
    arcade_shm_t    *shm;
    int             mouse_dx, mouse_dy;
    bool            playing, watched;
    HANDLE          timer;              // child_wait_frame's
    LONGLONG        next_frame, freq;   // QueryPerformanceCounter when the next frame may go, its ticks a second
} child;

// started for an arcade machine: no host to draw for is nothing to do
static void child_open(const char *name)
{
    sys_no_dialogs = true;
    child.mapping = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (child.mapping)
        child.shm = MapViewOfFile(child.mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(arcade_shm_t));
    if (!child.shm || child.shm->magic != ARCADE_MAGIC || child.shm->version != ARCADE_VERSION ||
        (child.shm->game != ARCADE_QUAKE && child.shm->game != ARCADE_QUAKE2 && child.shm->game != ARCADE_BOTH))
        exit(0);
    child.host = OpenProcess(SYNCHRONIZE, FALSE, child.shm->host_pid);
    child.game = child.shm->game;
    child.watched = true;
}

int CL_ArcadeChild(void)
{
    if (!child.looked) {
        // "+set arcade_child <name>" (arcade_start): there from the command
        // line's first pass on (common.c Com_AddEarlyCommands)
        cvar_t *var = Cvar_FindVar("arcade_child");
        if (!var) {
            if (com_initialized)
                child.looked = 1;   // past that pass: not a child
            return 0;
        }
        child.looked = 1;
        if (var->string[0])
            child_open(var->string);
    }
    return child.game;
}

// vid_rtx 2's window (unix/video.c VID_Init): none - its size, and active
bool CL_ArcadeChildVideo(void)
{
    if (!R_ModeChanged)
        return false;
    R_ModeChanged(ARCADE_WIDTH, ARCADE_HEIGHT, 0, 0, NULL);
    SCR_ModeChanged();
    CL_Activate(ACT_ACTIVATED);
    return true;
}

/*
60 FRAMES A SECOND, EXACTLY (Matt, 2026-12-09: "Lets cap the framerate to
60FPS on this too"): r_maxfps counts whole milliseconds - 60 is 16, which is
62.5 a second - so while it may be seen it draws as often as it may (r_maxfps
0, child_pace) and each frame waits here for its sixtieth of a second, on a
high-resolution waitable timer. Late, it goes at once and counts on from now.
Unseen it is r_maxfps 10's, which is exact, and never waits here.
*/
static void child_wait_frame(void)
{
    if (!child.playing && !child.watched)
        return;
    LARGE_INTEGER now;
    if (!child.freq) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        child.freq = f.QuadPart > 0 ? f.QuadPart : 1;
        child.timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!child.timer)   // before Windows 10 1803: a plain one
            child.timer = CreateWaitableTimerW(NULL, TRUE, NULL);
    }
    QueryPerformanceCounter(&now);
    const LONGLONG period = child.freq / 60;
    if (!child.next_frame || now.QuadPart - child.next_frame > period)
        child.next_frame = now.QuadPart;
    child.next_frame += period;
    const LONGLONG wait = child.next_frame - now.QuadPart;
    if (wait <= 0 || !child.timer)
        return;
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)((double)wait * 10000000.0 / (double)child.freq);   // relative, 100 ns
    if (SetWaitableTimer(child.timer, &due, 0, NULL, NULL, FALSE))
        WaitForSingleObject(child.timer, INFINITE);
}

/*
ITS FRAMES, IN ITS LOG (Matt, 2026-12-09: "when you switch between Quake and
Quake2 the arcade machine is running a little bit less smooth. Can you check
into it?"): every 10 seconds it may be seen, a line in logs/arcade.log - the
map, demos or played, frames a second, the time a frame took to make (the game,
the software renderer and the copy into the shared memory: everything but
child_wait_frame's wait) on average and at worst, the longest gap between two
frames, and how many came more than 20 ms after the one before (one a
sixtieth late at least). Measured from the frame's present to the next.
*/
static struct {
    LONGLONG    window, last, work_from;    // QueryPerformanceCounter: the 10 s began, the last present, its wait ended
    int         frames, late;
    double      work_sum, work_max, gap_max;    // ms
} cstat;

static void child_frame_stats(LONGLONG now)
{
    if (!child.freq)
        return;
    if (!child.playing && !child.watched) {
        cstat.window = 0;   // ten a second, unseen: not counted
        return;
    }
    const double ms = 1000.0 / (double)child.freq;
    if (!cstat.window) {
        memset(&cstat, 0, sizeof(cstat));
        cstat.window = cstat.last = now;
        return;
    }
    const double gap = (double)(now - cstat.last) * ms;
    const double work = cstat.work_from ? (double)(now - cstat.work_from) * ms : gap;
    cstat.last = now;
    cstat.frames++;
    cstat.work_sum += work;
    cstat.work_max = max(cstat.work_max, work);
    cstat.gap_max = max(cstat.gap_max, gap);
    if (gap > 20.0)
        cstat.late++;
    const double span = (double)(now - cstat.window) * ms;
    if (span < 10000.0)
        return;
    Com_Printf("Arcade frames: %s, %s - %.1f a second, made in %.2f ms (worst %.1f), longest gap %.1f ms, %d late (over 20 ms)\n",
               cl.mapname[0] ? cl.mapname : "(no map)", child.playing ? "played" : "demos",
               cstat.frames * 1000.0 / span, cstat.work_sum / cstat.frames, cstat.work_max, cstat.gap_max, cstat.late);
    cstat.window = now;
    cstat.frames = cstat.late = 0;
    cstat.work_sum = cstat.work_max = cstat.gap_max = 0;
}

// a finished frame (VID_PresentSoftware): the window's BGRX, as the GUI's RGBA,
// into a buffer neither the newest nor the host's
void CL_ArcadeChildPresent(const void *pixels, int pitch, int width, int height)
{
    arcade_shm_t *s = child.shm;
    if (!s || !pixels || width <= 0 || height <= 0)
        return;

    const LONG f = arcade_load(&s->front), r = arcade_load(&s->reading);
    int b = 0;
    while (b == f || b == r)
        b++;

    uint32_t *dst = s->pixels[b];
    for (int y = 0; y < ARCADE_HEIGHT; y++, dst += ARCADE_WIDTH) {
        const uint32_t *src = (const uint32_t *)((const byte *)pixels + (size_t)(y * height / ARCADE_HEIGHT) * pitch);
        if (width == ARCADE_WIDTH) {
            for (int x = 0; x < ARCADE_WIDTH; x++) {
                const uint32_t p = src[x];
                dst[x] = 0xFF000000u | ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
            }
        } else {
            for (int x = 0; x < ARCADE_WIDTH; x++) {
                const uint32_t p = src[x * width / ARCADE_WIDTH];
                dst[x] = 0xFF000000u | ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
            }
        }
    }
    InterlockedExchange(&s->front, b);
    InterlockedIncrement(&s->frame_seq);

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    child_frame_stats(now.QuadPart);
    child_wait_frame();
    QueryPerformanceCounter(&now);
    cstat.work_from = now.QuadPart;   // the next frame is made from here
}

// how often it draws: in view or played, 60 a second (child_wait_frame); else
// ten (main.c MIN_REF_HZ)
static void child_pace(void)
{
    Cvar_Set("r_maxfps", child.playing || child.watched ? "0" : "10");
}

// a game from its start: Quake II's base1, or the menu's "quake" (q2rtx.menu
// quake1) - id1's campaign from its start
static void child_start(int game)
{
    if (game == ARCADE_QUAKE2)
        Cbuf_AddText(&cmd_buffer, "popmenu; set nextserver \"\"; deathmatch 0; coop 0; maxclients 1; map base1\n");
    else
        Cbuf_AddText(&cmd_buffer, "popmenu; set nextserver \"\"; skill 1; deathmatch 0; coop 0; maxclients 1; "
                                  "set bot_match 0; set sp_campaign 0; map q1/start\n");
}

// the player took the cabinet: its game from the start, nothing of the
// demo's left over (a key the demo never saw, the console, a menu). Playing
// both, first which (q2rtx.menu arcade_pick -> arcade_play; Matt, 2026-12-09:
// "have a menu option when you start playing to choose quake1 or quake2"):
// over the demo, which then ends where it ends - not the next one, whose
// start would close the menu (common.c Com_AttractPlay's popmenu)
static void child_play(void)
{
    child.playing = true;
    Key_ClearStates();
    Con_Close(true);
    if (child.game == ARCADE_BOTH)
        Cbuf_AddText(&cmd_buffer, "popmenu; set nextserver \"\"; pushmenu arcade_pick\n");
    else
        child_start(child.game);
    child_pace();
}

// q2rtx.menu arcade_pick's rows: "arcade_play 1" Quake, 2 Quake II
static void child_play_f(void)
{
    const int game = atoi(Cmd_Argv(1));
    if (child.game != ARCADE_BOTH || !child.playing || (game != ARCADE_QUAKE && game != ARCADE_QUAKE2))
        return;
    child_start(game);
}

static void child_demos(void)
{
    child.playing = false;
    Key_ClearStates();
    Con_Close(true);
    Cbuf_AddText(&cmd_buffer, "popmenu; attract\n");   // common.c: its demos again
    child_pace();
}

// each frame (VID_PumpEvents): the host's events; gone, we go
void CL_ArcadeChildEvents(void)
{
    arcade_shm_t *s = child.shm;
    if (!s)
        return;
    // the host is gone: nothing of ours to keep (no config, the player's
    // console history left as the host wrote it)
    if (child.host && WaitForSingleObject(child.host, 0) == WAIT_OBJECT_0)
        TerminateProcess(GetCurrentProcess(), 0);

    child.mouse_dx += InterlockedExchange(&s->mouse_dx, 0);
    child.mouse_dy += InterlockedExchange(&s->mouse_dy, 0);

    LONG tail = s->in_tail;     // only we write it
    const LONG head = arcade_load(&s->in_head);
    while (tail != head) {
        const arcade_event_t e = s->in[tail & (ARCADE_RING - 1)];
        tail++;
        InterlockedExchange(&s->in_tail, tail);
        switch (e.type) {
        case ARCADE_EV_KEY:
            if (e.key > 0 && e.key < 256)
                Key_Event(e.key, e.down != 0, Sys_Milliseconds());
            break;
        case ARCADE_EV_PLAY:
            child_play();
            break;
        case ARCADE_EV_DEMOS:
            child_demos();
            break;
        case ARCADE_EV_WATCHED:
            child.watched = e.down != 0;
            child_pace();
            break;
        case ARCADE_EV_VOLUME:
            Cvar_Set(e.key ? "ogg_volume" : "s_volume", va("%g", e.value));
            break;
        }
    }
}

// the mouse (input.c's GetMotion): what the host sent since the last
bool CL_ArcadeChildMotion(int *dx, int *dy)
{
    *dx = child.mouse_dx;
    *dy = child.mouse_dy;
    child.mouse_dx = child.mouse_dy = 0;
    return true;
}

#else // _WIN32 && REF_SOFT

void CL_Arcade_Frame(void) {}
bool CL_Arcade_Picture(const byte **rgba, int *serial) { return false; }
bool CL_Arcade_KeyEvent(unsigned key, bool down) { return false; }
bool CL_Arcade_MouseMove(int dx, int dy) { return false; }
bool CL_Arcade_Quiet(void) { return false; }
bool CL_Arcade_Playing(void) { return false; }
void CL_Arcade_Init(void)
{
    Cvar_FullSet("d3_arcade_available", "0", CVAR_ROM, FROM_CODE);
}
int CL_Arcade_Games(void) { return 0; }
void CL_Arcade_Shutdown(void) {}

int CL_ArcadeChild(void) { return 0; }
bool CL_ArcadeChildVideo(void) { return false; }
void CL_ArcadeChildPresent(const void *pixels, int pitch, int width, int height) {}
void CL_ArcadeChildEvents(void) {}
bool CL_ArcadeChildMotion(int *dx, int *dy) { return false; }

#endif // !(_WIN32 && REF_SOFT)
