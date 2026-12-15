/*
d3host - the headless test host for the Doom 3 engine DLL (M2, 2026-11-27)

Loads d3engine.dll from beside itself, starts Doom 3 with no renderer and no
sound, runs it on the clock for a while and prints everything the engine
says, so a single-player map's scripts, AI and physics can be checked without
the game or any window:

    d3host [-base <dir>] [-save <dir>] [-seconds <n>] [-every <n>]
           [-renderer] [-hold <key> <from> <to>]... [-turn <dx> <at>]...
           [-scene <file>] [+cmd args]...
    d3host +map game/mars_city1
    d3host -seconds 60 +set fs_game d3xp +map game/erebus1
    d3host -renderer -hold w 3 8 -turn 400 9 -hold w 10 14 +map game/alphalabs1

-base   the folder holding base/ and d3xp/ (default C:/Q2RTX)
-save   configs and savegames (default d3save/ beside this program)
-seconds how long to run once init is done (default 30)
-every  seconds between position probes, "getviewpos" (default 5; 0 = none)
-renderer  run the renderer's front end (com_skipRenderer 0, null GL): the
        scene export - the view and the entity list - is printed at each probe
-hold   hold a key from <from> to <to> seconds after init: a letter, a
        digit, "space", "mouse1"
-turn   mouse motion of <dx> counts at <at> seconds (positive = right)
-scene  write the last scene's entity list there
-cmd    a line for Doom 3's console at <at> seconds after init: -cmd 2 "noclip";
        "!escape" is the host's Escape (skips a cinematic)
-guis   with -renderer: write the last scene's GUI screens there, gui_<n>.ppm
-movers with -renderer: at each probe, the skinned models (NPCs, monsters)
        that moved since the one before, and how many stood
-lights <file> <x> <y> <z> <radius>  with -renderer: every 0.1 s, the world
        lights within <radius> of the point (d3e_world_light_t): origin,
        colour, shade, flags, material - what client/doom3.c LIVE LIGHTS reads
-track <file> <text>  with -renderer: every 0.1 s, the scene's entities whose
        model name holds <text>: model, origin, shaderParms 0-3 (their colour)
-joints <file>  with -renderer: at the end, every skinned model in the scene
        (not the view weapon): model, flags, origin, axis rows, then each joint's
        3x4 matrix - to pose its .md5mesh offline (where its feet are drawn)
-look <file> <dx/s> <dy/s> <from> <to>  with -renderer: from <from> to <to>
        seconds the mouse moves steadily, <dx/s> <dy/s> counts a second, and
        every frame the player's view angles, look and look_ahead's turn
        (version 27, LOOK AHEAD) and the counts sent so far are written:
        "t frame look look_ahead pitch yaw turn_yaw turn_pitch sent_x sent_y"
-thread  the engine's frames on its own thread (API 28, THE GAME'S OWN THREAD):
        the scene read only between sync and unsync; -ticstats then times the
        engine's frames on that thread (late_ms), and the host's own time in
        frame() is printed at the end
-loading take the engine's loading screens (import.loading): counted, and
        any that came on another thread than the host's
-ticstats <skip>  with -renderer: how long the frames that ran a tic took,
        from <skip> seconds after init (mean, median, 95th, max) - the engine's
        cost per tic, to measure a change to it
-place <file> <names>  every 0.1 s, where the game has each named entity now
        (d3e_export_t.entity_place, version 19): comma-separated names, origin
        and axis rows; "none" when it has none

Exit code: 0 ran the whole time, 1 the engine quit, 2 fatal error, 3 crash.

Written fresh for Q2RTX: it only uses inc/doom3/d3engine.h. A test tool must
never put anything on the screen (Matt, 2026-11-27), so every Windows error
box is switched off and a crash is printed and ends the process.
*/

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <signal.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")

#include "doom3/d3engine.h"

static double clock_start;
static double clock_scale;

static double now_seconds(void)
{
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * clock_scale - clock_start;
}

static void host_print(const char *text)
{
    fputs(text, stdout);
    fflush(stdout);
}

// one stack frame: module+offset, and function and line from the build's PDBs
static void print_frame(HANDLE proc, DWORD64 addr)
{
    char module_name[MAX_PATH] = "?";
    HMODULE module = NULL;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(ULONG_PTR)addr, &module))
        GetModuleFileNameA(module, module_name, sizeof(module_name));
    const char *base_name = strrchr(module_name, '\\');
    base_name = base_name ? base_name + 1 : module_name;

    union {
        SYMBOL_INFO info;
        char        space[sizeof(SYMBOL_INFO) + 256];
    } sym;
    memset(&sym, 0, sizeof(sym));
    sym.info.SizeOfStruct = sizeof(SYMBOL_INFO);
    sym.info.MaxNameLen = 255;
    DWORD64 disp = 0;
    IMAGEHLP_LINE64 line;
    DWORD line_disp = 0;
    memset(&line, 0, sizeof(line));
    line.SizeOfStruct = sizeof(line);

    fprintf(stdout, "d3host:   %s+0x%llX", base_name, (unsigned long long)(addr - (DWORD64)(ULONG_PTR)module));
    if (SymFromAddr(proc, addr, &disp, &sym.info))
        fprintf(stdout, " %s+0x%llX", sym.info.Name, (unsigned long long)disp);
    if (SymGetLineFromAddr64(proc, addr, &line_disp, &line))
        fprintf(stdout, " (%s:%lu)", line.FileName, (unsigned long)line.LineNumber);
    fputs("\n", stdout);
}

static void walk_stack(HANDLE proc, CONTEXT ctx);
static DWORD WINAPI walk_thread(LPVOID unused);

static struct {
    HANDLE  proc, thread;
    CONTEXT ctx;
} walk_job;

static LONG WINAPI on_crash(EXCEPTION_POINTERS *ep)
{
    const EXCEPTION_RECORD *er = ep->ExceptionRecord;
    HANDLE proc = GetCurrentProcess();
    CONTEXT ctx = *ep->ContextRecord;

    /* First the fault itself, with no heap and no CRT stream: a crash inside
       the heap (corruption) would take a malloc in here down with it, and
       the buffered text with it (11-27, a crash that printed nothing). */
    {
        char line[512];
        char module_name[MAX_PATH] = "?";
        HMODULE module = NULL;
        DWORD written;
        fflush(stdout);
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)er->ExceptionAddress, &module))
            GetModuleFileNameA(module, module_name, sizeof(module_name));
        int n = wsprintfA(line, "\r\nd3host: CRASH: exception 0x%08lX at %s+0x%lX, thread %lu, %s address %p\r\n",
                          (unsigned long)er->ExceptionCode, module_name,
                          (unsigned long)((const char *)er->ExceptionAddress - (const char *)module),
                          GetCurrentThreadId(),
                          er->NumberParameters >= 2 ? (er->ExceptionInformation[0] == 8 ? "executing" :
                          er->ExceptionInformation[0] ? "writing" : "reading") : "-",
                          er->NumberParameters >= 2 ? (void *)er->ExceptionInformation[1] : NULL);
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)n, &written, NULL);
    }

    /* The walk runs on a thread of its own: after a stack overflow this one
       has no stack left to walk with (11-27, 0xC00000FD in d3engine.dll). */
    walk_job.proc = proc;
    walk_job.ctx = ctx;
    DuplicateHandle(proc, GetCurrentThread(), proc, &walk_job.thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    HANDLE walker = CreateThread(NULL, 1 << 20, walk_thread, NULL, 0, NULL);
    if (walker)
        WaitForSingleObject(walker, 20000);
    fflush(stdout);
    ExitProcess(3);
    return EXCEPTION_EXECUTE_HANDLER;
}

static DWORD WINAPI walk_thread(LPVOID unused)
{
    __try {
        walk_stack(walk_job.proc, walk_job.ctx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fputs("d3host:   (the stack walk faulted)\n", stdout);
    }
    fflush(stdout);
    return 0;
}

static void walk_stack(HANDLE proc, CONTEXT ctx)
{
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    SymInitialize(proc, NULL, TRUE);

    // a call through a NULL function pointer: start from the caller
    if (ctx.Rip == 0 && ctx.Rsp) {
        ctx.Rip = *(const DWORD64 *)(ULONG_PTR)ctx.Rsp;
        ctx.Rsp += 8;
        fputs("d3host:   (called a NULL function pointer)\n", stdout);
    }

    STACKFRAME64 sf;
    memset(&sf, 0, sizeof(sf));
    sf.AddrPC.Offset = ctx.Rip;
    sf.AddrPC.Mode = AddrModeFlat;
    sf.AddrFrame.Offset = ctx.Rbp;
    sf.AddrFrame.Mode = AddrModeFlat;
    sf.AddrStack.Offset = ctx.Rsp;
    sf.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 24; i++) {
        if (!sf.AddrPC.Offset)
            break;
        print_frame(proc, sf.AddrPC.Offset);
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, walk_job.thread, &sf, &ctx, NULL,
                         SymFunctionTableAccess64, SymGetModuleBase64, NULL))
            break;
    }
}

static void on_abort(int sig)
{
    fprintf(stdout, "\nd3host: abort() at %.1f s (a failed assert prints just above)\n", now_seconds());
    fflush(stdout);
    ExitProcess(3);
}

static void no_dialogs(void)
{
    // no Windows Error Reporting box, no "insert a disk", no CRT abort/assert box
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _set_error_mode(_OUT_TO_STDERR);
    signal(SIGABRT, on_abort);
    SetUnhandledExceptionFilter(on_crash);
}

/* SCRIPTED INPUT: keys and mouse motion as a host forwards them (d3engine.h INPUT) */
#define MAX_ACTIONS 64

typedef struct {
    double  at;
    int     type;       // 0 key, 1 mouse motion, 2 console command
    int     down;
    int     key, dx;
    const char *cmd;
    int     done;
} action_t;

static action_t actions[MAX_ACTIONS];
static int num_actions;

static int key_from_name(const char *name)
{
    if (!strcmp(name, "space"))
        return D3E_K_SPACE;
    if (!strcmp(name, "mouse1"))
        return D3E_K_MOUSE1;
    if (!strcmp(name, "shift"))
        return D3E_K_SHIFT;
    if (!strcmp(name, "ctrl"))
        return D3E_K_CTRL;
    if (strlen(name) == 1 && ((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= '0' && name[0] <= '9')))
        return name[0];
    return 0;
}

static void add_key(const char *name, double from, double to)
{
    int key = key_from_name(name);
    if (num_actions + 2 > MAX_ACTIONS || !key) {
        fprintf(stdout, "d3host: cannot hold key \"%s\"\n", name);
        return;
    }
    for (int i = 0; i < 2; i++) {
        action_t *a = &actions[num_actions++];
        memset(a, 0, sizeof(*a));
        a->at = i ? to : from;
        a->down = !i;
        a->key = key;
    }
}

// -look: a steady mouse, and what the view does with it (LOOK AHEAD)
static FILE *look_file;
static double look_rate[2], look_from, look_to, look_last, look_carry[2], look_sent[2];

static void look_send(const d3e_export_t *d3, double t)
{
    if (!look_file || t < look_from || t > look_to) {
        look_last = t;
        return;
    }
    const double dt = t - look_last;
    look_last = t;
    int n[2];
    for (int k = 0; k < 2; k++) {
        double c = look_rate[k] * dt + look_carry[k];
        n[k] = (int)c;
        look_carry[k] = c - n[k];
        look_sent[k] += n[k];
    }
    if (n[0] || n[1]) {
        d3e_input_t in;
        memset(&in, 0, sizeof(in));
        in.type = D3E_INPUT_MOUSE;
        in.dx = n[0];
        in.dy = n[1];
        d3->input(&in);
    }
}

static void look_write(const d3e_export_t *d3, double t)
{
    if (!look_file || t < look_from - 0.5 || t > look_to + 0.5)
        return;
    const d3e_scene_t *sc = d3->scene();
    float turn[2];
    int bits = d3->look_ahead(turn);
    fprintf(look_file, "%.4f %d %d %d %.4f %.4f %.4f %.4f %.0f %.0f\n", t, sc ? sc->frame : -1, sc ? sc->look : -1, bits,
            sc ? sc->view_angles[0] : 0.f, sc ? sc->view_angles[1] : 0.f, turn[0], turn[1], look_sent[0], look_sent[1]);
}

// -thread: the engine's frames on its own thread (API 28)
static int thread_mode;

// -loading: take the engine's loading screens (import.loading), counting them
// and the ones that came on another thread than this one (must be none)
static int loading_on;
static DWORD main_thread_id;
static int loading_calls, loading_wrong_thread;

static void host_loading(const unsigned char *rgba, int width, int height)
{
    loading_calls++;
    if (GetCurrentThreadId() != main_thread_id)
        loading_wrong_thread++;
    (void)rgba;
    (void)width;
    (void)height;
}

// -ticstats: the frames that made a new scene, and how long each took
static double ticstats_skip = -1;
static float *tic_ms;
static int num_tic_ms, alloc_tic_ms;

static int cmp_float(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static void ticstats_print(void)
{
    if (ticstats_skip < 0 || !num_tic_ms) {
        if (ticstats_skip >= 0)
            fprintf(stdout, "d3host: tic stats: no tics\n");
        return;
    }
    double sum = 0;
    for (int i = 0; i < num_tic_ms; i++)
        sum += tic_ms[i];
    qsort(tic_ms, num_tic_ms, sizeof(float), cmp_float);
    fprintf(stdout, "d3host: tic stats: %d tics, mean %.3f ms, median %.3f, 95th %.3f, max %.3f\n", num_tic_ms,
            sum / num_tic_ms, tic_ms[num_tic_ms / 2], tic_ms[(int)(num_tic_ms * 0.95)], tic_ms[num_tic_ms - 1]);
}

static void add_turn(int dx, double at)
{
    if (num_actions >= MAX_ACTIONS)
        return;
    action_t *a = &actions[num_actions++];
    memset(a, 0, sizeof(*a));
    a->type = 1;
    a->dx = dx;
    a->at = at;
}

static void add_cmd(double at, const char *cmd)
{
    if (num_actions >= MAX_ACTIONS)
        return;
    action_t *a = &actions[num_actions++];
    memset(a, 0, sizeof(*a));
    a->type = 2;
    a->cmd = cmd;
    a->at = at;
}

static void run_actions(const d3e_export_t *d3, double t)
{
    for (int i = 0; i < num_actions; i++) {
        action_t *a = &actions[i];
        if (a->done || t < a->at)
            continue;
        a->done = 1;
        d3e_input_t in;
        memset(&in, 0, sizeof(in));
        if (a->type == 2 && !strcmp(a->cmd, "!escape")) {
            // the host's Escape: skips a cinematic (d3e_export_t.escape)
            fprintf(stdout, "d3host: %.1f s: escape -> %d\n", t, d3->escape());
        } else if (a->type == 2) {
            char line[1024];
            snprintf(line, sizeof(line), "%s\n", a->cmd);
            d3->command(line);
            fprintf(stdout, "d3host: %.1f s: %s\n", t, a->cmd);
        } else if (a->type == 1) {
            // big motions in steps, as a mouse sends them
            int left = a->dx;
            while (left) {
                int step = left > 40 ? 40 : left < -40 ? -40 : left;
                in.type = D3E_INPUT_MOUSE;
                in.dx = step;
                d3->input(&in);
                left -= step;
            }
            fprintf(stdout, "d3host: %.1f s: mouse %d\n", t, a->dx);
        } else {
            in.type = D3E_INPUT_KEY;
            in.key = a->key;
            in.down = a->down;
            d3->input(&in);
            fprintf(stdout, "d3host: %.1f s: key %d %s\n", t, a->key, a->down ? "down" : "up");
        }
    }
}

static const char *kind_name(int kind)
{
    switch (kind) {
    case D3E_MODEL_STATIC:   return "static";
    case D3E_MODEL_MD5:      return "md5";
    case D3E_MODEL_PARTICLE: return "prt";
    default:                 return "other";
    }
}

static void print_scene(const d3e_scene_t *sc)
{
    if (!sc || !sc->has_view) {
        fputs("d3host:   scene: no view\n", stdout);
        return;
    }
    int kinds[5] = { 0 }, in_view = 0, md5_in_view = 0, weapons = 0;
    for (int i = 0; i < sc->num_entities; i++) {
        const d3e_entity_t *e = &sc->entities[i];
        kinds[e->kind >= 1 && e->kind <= 4 ? e->kind : 4]++;
        if (e->flags & D3E_ENT_IN_VIEW) {
            in_view++;
            if (e->kind == D3E_MODEL_MD5)
                md5_in_view++;
        }
        if (e->flags & D3E_ENT_WEAPON)
            weapons++;
    }
    fprintf(stdout, "d3host:   scene %d: view (%.1f %.1f %.1f) fwd (%.2f %.2f %.2f) fov %.1f x %.1f; "
            "%d entities (%d static, %d md5, %d prt, %d other), %d in view (%d md5), %d weapon\n",
            sc->frame, sc->view.origin[0], sc->view.origin[1], sc->view.origin[2],
            sc->view.axis[0][0], sc->view.axis[0][1], sc->view.axis[0][2], sc->view.fov_x, sc->view.fov_y,
            sc->num_entities, kinds[1], kinds[2], kinds[3], kinds[4], in_view, md5_in_view, weapons);
    for (int i = 0; i < sc->num_entities; i++) {
        const d3e_entity_t *e = &sc->entities[i];
        if (!(e->flags & (D3E_ENT_WEAPON)) && !(e->kind == D3E_MODEL_MD5 && (e->flags & D3E_ENT_IN_VIEW)))
            continue;
        fprintf(stdout, "d3host:     %s%s %s joints %d at (%.0f %.0f %.0f)%s\n", kind_name(e->kind),
                (e->flags & D3E_ENT_WEAPON) ? " WEAPON" : "", e->model, e->num_joints,
                e->origin[0], e->origin[1], e->origin[2], e->skin ? " skin" : "");
    }
}

// the GUI screens of the scene, listed; with a folder, each written there as
// gui_<n>.ppm (top row first, as the engine gives them)
static void print_guis(const d3e_scene_t *sc, const char *dir)
{
    if (!sc || !sc->has_view)
        return;
    fprintf(stdout, "d3host:   %d GUI screens\n", sc->num_guis);
    for (int i = 0; i < sc->num_guis; i++) {
        const d3e_gui_t *g = &sc->guis[i];
        long sum = 0;
        for (int p = 0; p < g->width * g->height * 4; p += 4)
            sum += g->rgba[p] + g->rgba[p + 1] + g->rgba[p + 2];
        fprintf(stdout, "d3host:     gui %d: %s on %s (slot %d) at (%.0f %.0f %.0f), serial %d, mean %.1f\n", i,
                g->material, g->model, g->entity_index, g->center[0], g->center[1], g->center[2], g->serial,
                (double)sum / (3.0 * g->width * g->height));
        if (!dir)
            continue;
        char path[MAX_PATH];
        snprintf(path, sizeof(path), "%s/gui_%d.ppm", dir, i);
        FILE *f = fopen(path, "wb");
        if (!f)
            continue;
        fprintf(f, "P6\n%d %d\n255\n", g->width, g->height);
        for (int p = 0; p < g->width * g->height; p++)
            fwrite(g->rgba + p * 4, 1, 3, f);
        fclose(f);
    }
}

/* the world lights' sounds (d3e_light_sound_t, API 13): how many, how many
   heard now, and the first few with their amplitude. Needs Doom 3's sound:
   +set s_noSound 0 (and +set s_volume_dB -60 to keep it quiet). */
static void print_light_sounds(const d3e_scene_t *sc)
{
    if (!sc || !sc->has_view)
        return;
    int heard = 0;
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < sc->num_light_sounds; i++) {
        const float a = sc->light_sounds[i].amplitude;
        heard += a > 0;
        lo = a < lo ? a : lo;
        hi = a > hi ? a : hi;
    }
    fprintf(stdout, "d3host:   %d light sounds, %d heard, amplitude %.3f..%.3f\n",
            sc->num_light_sounds, heard, sc->num_light_sounds ? lo : 0.0f, sc->num_light_sounds ? hi : 0.0f);
    for (int i = 0; i < sc->num_light_sounds && i < 6; i++) {
        const d3e_light_sound_t *l = &sc->light_sounds[i];
        fprintf(stdout, "d3host:     light sound at (%.0f %.0f %.0f) %.3f\n", l->origin[0], l->origin[1], l->origin[2], l->amplitude);
    }
}

/* the scene's particles and decals (d3e_quad_t): how many of each kind and
   blend, and the first of each picture with its colour and size; and the
   view weapon's lights (d3e_light_t), with their colour now (API 14 shade) */
static void print_quads(const d3e_scene_t *sc)
{
    if (!sc || !sc->has_view)
        return;
    for (int i = 0; i < sc->num_lights; i++) {
        const d3e_light_t *l = &sc->lights[i];
        fprintf(stdout, "d3host:   weapon light %d %s: %s at (%.1f %.1f %.1f), radius %.0f, colour %.2f %.2f %.2f, now %.3f %.3f %.3f\n",
                l->id, l->shader ? l->shader : "", l->point ? "point" : "projected", l->origin[0], l->origin[1], l->origin[2],
                l->radius[0], l->color[0], l->color[1], l->color[2], l->shade[0], l->shade[1], l->shade[2]);
    }
    int counts[3][3] = { { 0 } }, weapon = 0;
    for (int i = 0; i < sc->num_quads; i++) {
        const d3e_quad_t *q = &sc->quads[i];
        if (q->kind >= 0 && q->kind < 3 && q->blend >= 0 && q->blend < 3)
            counts[q->kind][q->blend]++;
        weapon += (q->flags & D3E_QUADF_WEAPON) != 0;
    }
    fprintf(stdout, "d3host:   %d quads: particles %d add, %d blend, %d darken; decals %d add, %d blend, %d darken; "
            "deformed %d add, %d blend, %d darken (%d on the gun)\n",
            sc->num_quads, counts[0][0], counts[0][1], counts[0][2], counts[1][0], counts[1][1], counts[1][2],
            counts[2][0], counts[2][1], counts[2][2], weapon);
    const char *shown[24];
    int numshown = 0;
    for (int i = 0; i < sc->num_quads && numshown < 24; i++) {
        const d3e_quad_t *q = &sc->quads[i];
        int seen = 0;
        for (int k = 0; k < numshown && !seen; k++)
            seen = !strcmp(shown[k], q->image);
        if (seen)
            continue;
        shown[numshown++] = q->image;
        float edge = 0;
        for (int c = 0; c < 3; c++)
            edge += (q->corner[1][c] - q->corner[0][c]) * (q->corner[1][c] - q->corner[0][c]);
        fprintf(stdout, "d3host:     %s %s (%s) blend %d at (%.2f %.2f %.2f), edge %.1f, colour %.2f %.2f %.2f %.2f",
                q->kind == D3E_QUAD_DEFORM ? "deformed" : q->kind ? "decal" : "particle", q->image,
                q->system ? q->system : "?", q->blend, q->corner[0][0], q->corner[0][1], q->corner[0][2],
                sqrtf(edge), q->color[0], q->color[1], q->color[2], q->color[3]);
        if (q->flags & D3E_QUADF_ST)
            fprintf(stdout, ", st (%.3f %.3f) (%.3f %.3f) (%.3f %.3f) (%.3f %.3f)%s", q->st[0][0], q->st[0][1],
                    q->st[1][0], q->st[1][1], q->st[2][0], q->st[2][1], q->st[3][0], q->st[3][1],
                    (q->flags & D3E_QUADF_CLAMP) ? " clamped" : "");
        if (q->depth_hack > 0)
            fprintf(stdout, ", depth hack %.0f", q->depth_hack);
        fprintf(stdout, "%s\n", (q->flags & D3E_QUADF_WEAPON) ? ", on the gun" : "");
    }
    /* the wounds (API 21): how many, and the first triangle of each entity's
       with its picture, mesh, vertices and (s, t) */
    fprintf(stdout, "d3host:   %d wound triangles\n", sc->num_wounds);
    for (int i = 0; i < sc->num_wounds; i++) {
        const d3e_wound_t *w = &sc->wounds[i];
        if (i && sc->wounds[i - 1].entity == w->entity)
            continue;
        int n = 0;
        while (i + n < sc->num_wounds && sc->wounds[i + n].entity == w->entity)
            n++;
        const d3e_entity_t *e = w->entity >= 0 && w->entity < sc->num_entities ? &sc->entities[w->entity] : NULL;
        fprintf(stdout, "d3host:     %s: %d, %s blend %d colour %.2f %.2f %.2f, mesh %d verts %d %d %d, "
                "st (%.2f %.2f) (%.2f %.2f) (%.2f %.2f)\n", e && e->model ? e->model : "?", n, w->image, w->blend,
                w->color[0], w->color[1], w->color[2], w->mesh, w->vert[0], w->vert[1], w->vert[2],
                w->st[0][0], w->st[0][1], w->st[1][0], w->st[1][1], w->st[2][0], w->st[2][1]);
        // all its triangles' (s, t): the spread over the body (0.5 = a hit's middle), and how
        // many corners fall in the picture's dark middle (0.35..0.65 both ways)
        float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
        int mid = 0;
        for (int j = 0; j < n; j++)
            for (int k = 0; k < 3; k++) {
                const float *st = sc->wounds[i + j].st[k];
                for (int c = 0; c < 2; c++) {
                    lo[c] = st[c] < lo[c] ? st[c] : lo[c];
                    hi[c] = st[c] > hi[c] ? st[c] : hi[c];
                }
                mid += st[0] > 0.35f && st[0] < 0.65f && st[1] > 0.35f && st[1] < 0.65f;
            }
        fprintf(stdout, "d3host:       s %.2f..%.2f, t %.2f..%.2f, %d of %d corners in the middle\n",
                lo[0], hi[0], lo[1], hi[1], mid, 3 * n);
    }
}

/* -screen: the 2D over the view as the engine drew it last - the HUD, the
   PDA, or one of its own menus (the main menu with no map given) - over black */
static void write_screen(const d3e_scene_t *sc, const char *path)
{
    fprintf(stdout, "d3host: menu %d, in game %d, screen %dx%d\n", sc ? sc->menu : -1, sc ? sc->in_game : -1,
            sc ? sc->screen_width : 0, sc ? sc->screen_height : 0);
    if (!sc || !sc->screen_rgba || sc->screen_width <= 0 || sc->screen_height <= 0)
        return;
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P6\n%d %d\n255\n", sc->screen_width, sc->screen_height);
    // the colours are straight since API 26: over black, each is its alpha times itself
    for (int p = 0; p < sc->screen_width * sc->screen_height; p++) {
        const unsigned char *in = sc->screen_rgba + p * 4;
        unsigned char rgb[3];
        for (int c = 0; c < 3; c++)
            rgb[c] = (unsigned char)((in[c] * in[3] + 127) / 255);
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static void write_scene(const d3e_scene_t *sc, const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    for (int i = 0; sc && i < sc->num_entities; i++) {
        const d3e_entity_t *e = &sc->entities[i];
        // last: its route from the view through open portals (API 25), -1 none
        fprintf(f, "%d\t%s\t%d\t0x%x\t%.2f %.2f %.2f\t%s\t%s\t%s\t%d\t%.0f\n", e->entity_num, kind_name(e->kind),
                e->num_joints, e->flags, e->origin[0], e->origin[1], e->origin[2], e->model,
                e->skin ? e->skin : "-", e->shader ? e->shader : "-", e->index, e->route);
    }
    fclose(f);
}

/* -quads: every quad of the scene, all four corners, at each probe (appended),
   with the view and the entities whose model names match `quads_match` */
static void write_quads(const d3e_scene_t *sc, FILE *f, double at, const char *match)
{
    if (!f || !sc || !sc->has_view)
        return;
    const d3e_view_t *v = &sc->view;
    fprintf(f, "T %.3f time %d view %.2f %.2f %.2f fwd %.4f %.4f %.4f left %.4f %.4f %.4f up %.4f %.4f %.4f fov %.2f %.2f\n",
            at, v->time, v->origin[0], v->origin[1], v->origin[2], v->axis[0][0], v->axis[0][1], v->axis[0][2],
            v->axis[1][0], v->axis[1][1], v->axis[1][2], v->axis[2][0], v->axis[2][1], v->axis[2][2], v->fov_x, v->fov_y);
    for (int i = 0; i < sc->num_entities; i++) {
        const d3e_entity_t *e = &sc->entities[i];
        if (!match || !e->model || !strstr(e->model, match))
            continue;
        fprintf(f, "E %d %s 0x%x %s at %.2f %.2f %.2f\n", e->entity_num, kind_name(e->kind), e->flags, e->model,
                e->origin[0], e->origin[1], e->origin[2]);
    }
    for (int i = 0; i < sc->num_quads; i++) {
        const d3e_quad_t *q = &sc->quads[i];
        fprintf(f, "Q %d kind %d blend %d flags 0x%x img %s mask %s sys %s haze %.3f %.3f %.3f col %.2f %.2f %.2f %.2f",
                i, q->kind, q->blend, q->flags, q->image ? q->image : "-", q->mask && *q->mask ? q->mask : "-",
                q->system && *q->system ? q->system : "-", q->haze[0], q->haze[1], q->haze[2],
                q->color[0], q->color[1], q->color[2], q->color[3]);
        for (int k = 0; k < 4; k++)
            fprintf(f, " c%d %.2f %.2f %.2f", k, q->corner[k][0], q->corner[k][1], q->corner[k][2]);
        if (q->flags & D3E_QUADF_ST)
            for (int k = 0; k < 4; k++)
                fprintf(f, " st%d %.3f %.3f", k, q->st[k][0], q->st[k][1]);
        fputc('\n', f);
    }
    fflush(f);
}

/* -joints: the skinned models' poses, one block each */
static void write_joints(const d3e_scene_t *sc, const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    for (int i = 0; sc && i < sc->num_entities; i++) {
        const d3e_entity_t *e = &sc->entities[i];
        if (e->kind != D3E_MODEL_MD5 || !e->joints || e->num_joints <= 0 || (e->flags & D3E_ENT_WEAPON))
            continue;
        fprintf(f, "E %d %s 0x%x %d  %.3f %.3f %.3f", e->entity_num, e->model ? e->model : "-", e->flags,
                e->num_joints, e->origin[0], e->origin[1], e->origin[2]);
        for (int k = 0; k < 3; k++)
            fprintf(f, "  %.5f %.5f %.5f", e->axis[k][0], e->axis[k][1], e->axis[k][2]);
        fputc('\n', f);
        for (int j = 0; j < e->num_joints; j++) {
            const float *m = e->joints + j * 12;
            fprintf(f, "J");
            for (int k = 0; k < 12; k++)
                fprintf(f, " %.5f", m[k]);
            fputc('\n', f);
        }
    }
    fclose(f);
}

/* -movers: each skinned model's place at the last probe, by entity number;
   the ones that moved more than 8 units since, and the count that did not */
#define MOVERS_MAX 4096
static float mover_at[MOVERS_MAX][3];
static int mover_seen[MOVERS_MAX];

static void print_movers(const d3e_scene_t *sc, int probe)
{
    int moved = 0, stood = 0;
    for (int i = 0; sc && sc->has_view && i < sc->num_entities; i++) {
        const d3e_entity_t *e = &sc->entities[i];
        if (e->kind != D3E_MODEL_MD5 || (e->flags & D3E_ENT_WEAPON) || e->entity_num < 0 ||
            e->entity_num >= MOVERS_MAX)
            continue;
        float *at = mover_at[e->entity_num];
        if (mover_seen[e->entity_num] == probe - 1 && probe > 1) {
            float dx = e->origin[0] - at[0], dy = e->origin[1] - at[1], dz = e->origin[2] - at[2];
            float d = dx * dx + dy * dy + dz * dz;
            if (d > 64.0f) {
                moved++;
                fprintf(stdout, "d3host:     moved %d %s: (%.0f %.0f %.0f) -> (%.0f %.0f %.0f)\n", e->entity_num,
                        e->model, at[0], at[1], at[2], e->origin[0], e->origin[1], e->origin[2]);
            } else {
                stood++;
            }
        }
        at[0] = e->origin[0];
        at[1] = e->origin[1];
        at[2] = e->origin[2];
        mover_seen[e->entity_num] = probe;
    }
    fprintf(stdout, "d3host:   movers: %d moved, %d stood\n", moved, stood);
}

static void folder_of_this_program(char *out, size_t size)
{
    DWORD len = GetModuleFileNameA(NULL, out, (DWORD)size);
    if (!len || len >= size) {
        out[0] = 0;
        return;
    }
    while (len > 0 && out[len - 1] != '\\' && out[len - 1] != '/')
        len--;
    out[len] = 0;
}

/* -lights: the world lights near a point, one block per sample */
static void write_lights(FILE *f, const d3e_scene_t *sc, double t, const float *at, float radius)
{
    if (!f || !sc || !sc->world_lights)
        return;
    fprintf(f, "T %.2f %d\n", t, sc->num_world_lights);
    for (int i = 0; i < sc->num_world_lights; i++) {
        const d3e_world_light_t *l = &sc->world_lights[i];
        float d2 = 0;
        for (int k = 0; k < 3; k++)
            d2 += (l->origin[k] - at[k]) * (l->origin[k] - at[k]);
        if (d2 > radius * radius)
            continue;
        fprintf(f, "L %.1f %.1f %.1f  %.3f %.3f %.3f  %.3f %.3f %.3f  %d %s\n",
                l->origin[0], l->origin[1], l->origin[2], l->color[0], l->color[1], l->color[2],
                l->shade[0], l->shade[1], l->shade[2], l->flags, l->material);
    }
}

/* -place: where the game has each named entity now (API version 19) */
static void write_place(FILE *f, const d3e_export_t *d3, double t, const char *names)
{
    char name[128];
    if (!f || !names)
        return;
    fprintf(f, "T %.2f\n", t);
    for (const char *s = names; *s; ) {
        size_t n = strcspn(s, ",");
        if (n >= sizeof(name))
            n = sizeof(name) - 1;
        memcpy(name, s, n);
        name[n] = 0;
        s += n + (s[n] == ',');
        float o[3], a[3][3];
        if (d3->entity_place(name, o, a))
            fprintf(f, "P %s  %.2f %.2f %.2f  %.3f %.3f %.3f  %.3f %.3f %.3f  %.3f %.3f %.3f\n", name,
                    o[0], o[1], o[2], a[0][0], a[0][1], a[0][2], a[1][0], a[1][1], a[1][2],
                    a[2][0], a[2][1], a[2][2]);
        else
            fprintf(f, "P %s none\n", name);
    }
}

/* -track: the entities whose model name holds `text`, one block per sample */
static void write_track(FILE *f, const d3e_scene_t *sc, double t, const char *text)
{
    if (!f || !sc || !sc->entities)
        return;
    fprintf(f, "T %.2f\n", t);
    for (int i = 0; i < sc->num_entities; i++) {
        const d3e_entity_t *e = &sc->entities[i];
        if (!e->model || !strstr(e->model, text))
            continue;
        fprintf(f, "E %d %s  %.1f %.1f %.1f  %.3f %.3f %.3f %.3f\n", e->index, e->model,
                e->origin[0], e->origin[1], e->origin[2],
                e->shader_parms[0], e->shader_parms[1], e->shader_parms[2], e->shader_parms[3]);
    }
}

// this process's threads (-restart: none of the engine's left once its DLL is gone)
static int count_threads(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return -1;
    THREADENTRY32 te;
    te.dwSize = sizeof(te);
    int n = 0;
    const DWORD self = GetCurrentProcessId();
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        n += te.th32OwnerProcessID == self;
    CloseHandle(snap);
    return n;
}

static double private_mb(void)
{
    PROCESS_MEMORY_COUNTERS_EX pmc;
    pmc.cb = sizeof(pmc);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof(pmc)))
        return -1.0;
    return pmc.PrivateUsage / (1024.0 * 1024.0);
}

int main(int argc, char **argv)
{
    char here[MAX_PATH], dll_path[MAX_PATH], save_default[MAX_PATH];
    const char *base = "C:/Q2RTX", *save = NULL, *scene_file = NULL, *gui_dir = NULL, *screen_file = NULL;
    const char *joints_file = NULL;
    double seconds = 30, every = 5;
    int renderer = 0, movers = 0, probes = 0;
    FILE *lights_file = NULL, *track_file = NULL, *place_file = NULL;
    FILE *quads_file = NULL;
    const char *quads_match = NULL;
    const char *track_text = NULL, *place_names = NULL;
    float lights_at[3] = { 0, 0, 0 }, lights_radius = 0;
    float button_at[8][2];
    int num_button_at = 0;
    int floor_probe = 0;
    int restarts = 0;       // -restart n: shut down, unload the DLL, load it again and run again, n times
    const char *engine_argv[256];
    int engine_argc = 0, i;

    no_dialogs();
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);

    {
        LARGE_INTEGER f, c;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&c);
        clock_scale = 1.0 / (double)f.QuadPart;
        clock_start = (double)c.QuadPart * clock_scale;
    }

    folder_of_this_program(here, sizeof(here));
    snprintf(dll_path, sizeof(dll_path), "%sd3engine.dll", here);
    snprintf(save_default, sizeof(save_default), "%sd3save", here);
    save = save_default;

    // no renderer, no sound: the engine's front end, game and scripts only
    engine_argv[engine_argc++] = "+set";
    engine_argv[engine_argc++] = "com_skipRenderer";
    engine_argv[engine_argc++] = "1";
    // with the renderer: no shadow volumes, no image loads (nothing draws)
    engine_argv[engine_argc++] = "+set";
    engine_argv[engine_argc++] = "r_shadows";
    engine_argv[engine_argc++] = "0";
    engine_argv[engine_argc++] = "+set";
    engine_argv[engine_argc++] = "image_preload";
    engine_argv[engine_argc++] = "0";
    engine_argv[engine_argc++] = "+set";
    engine_argv[engine_argc++] = "s_noSound";
    engine_argv[engine_argc++] = "1";

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-base") && i + 1 < argc)
            base = argv[++i];
        else if (!strcmp(argv[i], "-save") && i + 1 < argc)
            save = argv[++i];
        else if (!strcmp(argv[i], "-seconds") && i + 1 < argc)
            seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "-every") && i + 1 < argc)
            every = atof(argv[++i]);
        else if (!strcmp(argv[i], "-renderer"))
            renderer = 1;
        else if (!strcmp(argv[i], "-movers"))
            movers = 1;
        else if (!strcmp(argv[i], "-place") && i + 2 < argc) {
            place_file = fopen(argv[i + 1], "w");
            place_names = argv[i + 2];
            i += 2;
        } else if (!strcmp(argv[i], "-quads") && i + 2 < argc) {
            quads_file = fopen(argv[i + 1], "w");
            quads_match = argv[i + 2];
            i += 2;
        } else if (!strcmp(argv[i], "-track") && i + 2 < argc) {
            track_file = fopen(argv[i + 1], "w");
            track_text = argv[i + 2];
            i += 2;
        } else if (!strcmp(argv[i], "-lights") && i + 5 < argc) {
            lights_file = fopen(argv[i + 1], "w");
            for (int k = 0; k < 3; k++)
                lights_at[k] = (float)atof(argv[i + 2 + k]);
            lights_radius = (float)atof(argv[i + 5]);
            i += 5;
        }
        else if (!strcmp(argv[i], "-hold") && i + 3 < argc) {
            add_key(argv[i + 1], atof(argv[i + 2]), atof(argv[i + 3]));
            i += 3;
        } else if (!strcmp(argv[i], "-thread")) {
            thread_mode = 1;
        } else if (!strcmp(argv[i], "-loading")) {
            loading_on = 1;
        } else if (!strcmp(argv[i], "-ticstats") && i + 1 < argc) {
            ticstats_skip = atof(argv[++i]);
        } else if (!strcmp(argv[i], "-look") && i + 5 < argc) {
            look_file = fopen(argv[i + 1], "w");
            look_rate[0] = atof(argv[i + 2]);
            look_rate[1] = atof(argv[i + 3]);
            look_from = atof(argv[i + 4]);
            look_to = atof(argv[i + 5]);
            i += 5;
        } else if (!strcmp(argv[i], "-turn") && i + 2 < argc) {
            add_turn(atoi(argv[i + 1]), atof(argv[i + 2]));
            i += 2;
        } else if (!strcmp(argv[i], "-cmd") && i + 2 < argc) {
            add_cmd(atof(argv[i + 1]), argv[i + 2]);
            i += 2;
        } else if (!strcmp(argv[i], "-guis") && i + 1 < argc)
            gui_dir = argv[++i];
        else if (!strcmp(argv[i], "-scene") && i + 1 < argc)
            scene_file = argv[++i];
        else if (!strcmp(argv[i], "-joints") && i + 1 < argc)
            joints_file = argv[++i];
        else if (!strcmp(argv[i], "-screen") && i + 1 < argc)
            screen_file = argv[++i];
        else if (!strcmp(argv[i], "-floor"))
            floor_probe = 1;
        else if (!strcmp(argv[i], "-restart") && i + 1 < argc)
            restarts = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-menubutton") && i + 2 < argc && num_button_at < 8) {
            // the main menu's host button (menu_button) under x y, at the end
            button_at[num_button_at][0] = (float)atof(argv[++i]);
            button_at[num_button_at][1] = (float)atof(argv[++i]);
            num_button_at++;
        }
        else if (engine_argc < (int)(sizeof(engine_argv) / sizeof(engine_argv[0])) - 1)
            engine_argv[engine_argc++] = argv[i];
    }
    if (renderer)
        engine_argv[2] = "0";   // com_skipRenderer
    engine_argv[engine_argc] = NULL;

    const int threads_before = count_threads();
    const double mb_before = private_mb();
    int run = 0;
load_engine:;
    /* -restart (2026-12-06, Q2RTX's SHUT DOWN WHEN ANOTHER GAME PLAYS: the
       engine shut down and its DLL let go of when another game plays, loaded
       again - a new engine, d3e_init running once a load - when Doom 3 is
       picked again) */
    if (run > 0)
        fprintf(stdout, "d3host: run %d - loading the DLL again\n", run + 1);
    HMODULE dll = LoadLibraryA(dll_path);
    if (!dll) {
        fprintf(stdout, "d3host: cannot load %s (error %lu)\n", dll_path, GetLastError());
        return 2;
    }
    d3e_get_api_t get_api = (d3e_get_api_t)GetProcAddress(dll, D3E_GET_API_NAME);
    static d3e_import_t import;
    import.api_version = D3E_API_VERSION;
    import.base_path = base;
    import.save_path = save;
    import.print = host_print;
    main_thread_id = GetCurrentThreadId();
    if (loading_on)
        import.loading = host_loading;
    const d3e_export_t *d3 = get_api ? get_api(&import) : NULL;
    if (!d3) {
        fprintf(stdout, "d3host: %s has no %s for API version %d\n", dll_path, D3E_GET_API_NAME, D3E_API_VERSION);
        return 2;
    }

    fprintf(stdout, "d3host: base %s, save %s, %.0f s\nd3host: command line:", base, save, seconds);
    for (i = 0; i < engine_argc; i++)
        fprintf(stdout, " %s", engine_argv[i]);
    fputs("\n", stdout);
    fflush(stdout);

    int state = d3->init(engine_argc, engine_argv);
    double init_done = now_seconds();
    fprintf(stdout, "d3host: init %s in %.1f s\n", state == D3E_RUNNING ? "done" : "FAILED", init_done);
    fflush(stdout);

    // -thread: the engine's frames on its own thread (version 28); the scene
    // read only between sync and unsync
    if (thread_mode && state == D3E_RUNNING) {
        d3->threaded(1);
        fprintf(stdout, "d3host: the engine's frames on its own thread\n");
    }

    long frames = 0;
    double next_probe = init_done + every, slowest = 0, next_lights = init_done, host_ms = 0;
    int seen_frame = 0;     // the last scene read (-thread: when the engine was held)
    while (state == D3E_RUNNING && now_seconds() - init_done < seconds) {
        double t = now_seconds();
        // -thread: as the game does - the engine held only between its
        // thread's frames, never waited for (a map's load is waited for in
        // frame(), its loading screens shown on this thread)
        int held = !thread_mode || d3->sync(0);
        if (held && every > 0 && t >= next_probe) {
            fprintf(stdout, "d3host: %.1f s, %ld frames: ", t, frames);
            fflush(stdout);
            d3->command("getviewpos\n");
            next_probe = t + every;
            if (renderer && movers) {
                print_movers(d3->scene(), ++probes);
            } else if (renderer) {
                print_scene(d3->scene());
                print_guis(d3->scene(), NULL);
                print_quads(d3->scene());
                print_light_sounds(d3->scene());
            }
            if (renderer && quads_file)
                write_quads(d3->scene(), quads_file, t - init_done, quads_match);
        }
        if (held && (lights_file || track_file || place_file) && t >= next_lights &&
            (renderer || (place_file && !lights_file && !track_file))) {
            if (renderer && lights_file)
                write_lights(lights_file, d3->scene(), t - init_done, lights_at, lights_radius);
            if (renderer && track_file)
                write_track(track_file, d3->scene(), t - init_done, track_text);
            if (place_file)
                write_place(place_file, d3, t - init_done, place_names);
            next_lights = t + 0.1;
        }
        // -thread: a new scene seen here is one its thread made since
        if (held && thread_mode && ticstats_skip >= 0 && renderer && t - init_done >= ticstats_skip &&
            d3->scene() && d3->scene()->has_view && d3->scene()->frame != seen_frame) {
            if (num_tic_ms == alloc_tic_ms) {
                alloc_tic_ms = alloc_tic_ms ? alloc_tic_ms * 2 : 4096;
                tic_ms = (float *)realloc(tic_ms, alloc_tic_ms * sizeof(float));
            }
            tic_ms[num_tic_ms++] = d3->scene()->late_ms;
        }
        if (held && renderer && d3->scene())
            seen_frame = d3->scene()->frame;
        if (thread_mode && held)
            d3->unsync();
        run_actions(d3, t - init_done);
        look_send(d3, t - init_done);
        const double frame_start = now_seconds();
        state = d3->frame();
        host_ms += (now_seconds() - frame_start) * 1000.0;
        held = state == D3E_RUNNING && (!thread_mode || d3->sync(0));
        if (held && ticstats_skip >= 0 && renderer && t - init_done >= ticstats_skip &&
            d3->scene() && d3->scene()->has_view && d3->scene()->frame != seen_frame) {
            if (num_tic_ms == alloc_tic_ms) {
                alloc_tic_ms = alloc_tic_ms ? alloc_tic_ms * 2 : 4096;
                tic_ms = (float *)realloc(tic_ms, alloc_tic_ms * sizeof(float));
            }
            // threaded: the engine's own frame, from its tic to its scene
            tic_ms[num_tic_ms++] = thread_mode ? d3->scene()->late_ms : (float)((now_seconds() - t) * 1000.0);
        }
        if (held && renderer)
            look_write(d3, t - init_done);
        if (held && renderer && d3->scene())
            seen_frame = d3->scene()->frame;
        if (thread_mode && held)
            d3->unsync();
        frames++;
        double took = now_seconds() - t;
        if (took > slowest)
            slowest = took;
        if (took < 0.001)
            Sleep(1);
    }

    double ran = now_seconds() - init_done;
    fprintf(stdout, "d3host: the host's thread spent %.1f ms in frame() over %ld frames (%.3f ms a frame)\n", host_ms,
            frames, frames ? host_ms / frames : 0.0);
    if (loading_on)
        fprintf(stdout, "d3host: %d loading screens, %d of them on another thread\n", loading_calls,
                loading_wrong_thread);
    if (thread_mode && state == D3E_RUNNING) {
        d3->threaded(0);    // the rest on this thread
        fprintf(stdout, "d3host: the engine's frames back on this thread\n");
    }
    if (state == D3E_RUNNING) {
        fputs("d3host: last position: ", stdout);
        fflush(stdout);
        d3->command("getviewpos\n");
        state = d3->frame();
        if (renderer) {
            print_scene(d3->scene());
            print_guis(d3->scene(), gui_dir);
            print_quads(d3->scene());
            print_light_sounds(d3->scene());
        }
        if (scene_file)
            write_scene(d3->scene(), scene_file);
        if (joints_file)
            write_joints(d3->scene(), joints_file);
        if (screen_file)
            write_screen(d3->scene(), screen_file);
        for (i = 0; i < num_button_at; i++)
            fprintf(stdout, "d3host: menu button at %g %g: %d\n", button_at[i][0], button_at[i][1],
                    d3->menu_button(button_at[i][0], button_at[i][1]));
        // the floor under the view, from the map's collision (API 23, THE BLOODY MELT)
        if (floor_probe && renderer && d3->scene()) {
            const float *eye = d3->scene()->view.origin;
            float hit[3], normal[3];
            int found = d3->floor_below(eye, 256.0f, hit, normal);
            fprintf(stdout, "d3host: floor below (%.1f %.1f %.1f): %d", eye[0], eye[1], eye[2], found);
            if (found)
                fprintf(stdout, " at (%.1f %.1f %.1f), %.1f under, normal (%.2f %.2f %.2f)", hit[0], hit[1], hit[2],
                        eye[2] - hit[2], normal[0], normal[1], normal[2]);
            fputc('\n', stdout);
        }
    }

    int code = state == D3E_RUNNING ? 0 : state == D3E_QUIT ? 1 : 2;
    if (state == D3E_FATAL)
        fprintf(stdout, "\nd3host: FATAL: %s\n", d3->error());

    d3->shutdown();
    if (restarts > 0 && code == 0) {
        restarts--;
        run++;
        const int threads_loaded = count_threads();
        const BOOL freed = FreeLibrary(dll);
        const HMODULE still = GetModuleHandleA(dll_path);
        fprintf(stdout, "d3host: run %d shut down in %.1f s; threads %d before the DLL, %d after shutdown, "
                "%d after FreeLibrary (%s, the DLL %s); private memory %.0f MB before, %.0f MB now\n",
                run, ran, threads_before, threads_loaded, count_threads(), freed ? "ok" : "FAILED",
                still ? "STILL LOADED" : "unloaded", mb_before, private_mb());
        fflush(stdout);
        if (!freed || still)
            return 4;
        clock_start = now_seconds() + clock_start;  // the next run's clock from now
        goto load_engine;
    }
    if (lights_file)
        fclose(lights_file);
    if (track_file)
        fclose(track_file);
    if (place_file)
        fclose(place_file);
    if (look_file)
        fclose(look_file);
    ticstats_print();
    fprintf(stdout, "d3host: %ld frames in %.1f s (slowest %.0f ms), exit %d\n", frames, ran, slowest * 1000, code);
    fflush(stdout);
    return code;
}
