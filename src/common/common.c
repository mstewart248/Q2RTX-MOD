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

//
// common.c -- misc functions used in client and server
//

#include "shared/shared.h"

#include "common/bsp.h"
#include "common/q3shader.h"
#include "common/d3material.h"
#include "common/d3model.h"
#include "common/cmd.h"
#include "common/cmodel.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/error.h"
#include "common/field.h"
#include "common/fifo.h"
#include "common/files.h"
#include "common/math.h"
#include "common/mdfour.h"
#include "common/msg.h"
#include "common/net/net.h"
#include "common/net/chan.h"
#include "common/pmove.h"
#include "common/prompt.h"
#include "common/protocol.h"
#include "common/tests.h"
#include "common/utils.h"
#include "common/zone.h"
#include "common/cpuprof.h"

#include "client/client.h"
#include "client/keys.h"
#include "server/server.h"
#include "shared/q3huff.h"
#include "system/system.h"
#include "system/hunk.h"
#include "mod_version.h"

#include <setjmp.h>

#ifdef _WIN32
#include <Windows.h>
#endif

static jmp_buf  com_abortframe;    // an ERR_DROP occured, exit the entire frame

/* MSVC's longjmp UNWINDS every frame between Com_Error and the setjmp (RtlUnwindEx,
   running each frame's language handler) - and an ERR_DROP has by then unloaded the
   game DLL (SV_Shutdown). A gi.error left frames of that freed code on the stack;
   the unwinder could not read them, walked off into stale stack, and ran a stray
   handler. Matt, 2026-11-16: base1, then "map q3dm0" -> "Couldn't find spawn
   point" -> 0xc0000409 (stack cookie fast fail) in nvwgf2umx.dll, five seconds
   later; the dump's main thread was PF_error > Com_Error > longjmp > RtlUnwindEx.
   A zero Frame makes longjmp a plain register restore, which is what gcc's always
   is (the Linux build, Q2PRO's MinGW builds). Nothing in between needs its unwind:
   the engine is C, and the C++ game DLL is the code being unloaded. q2rtx.exe is
   not /CETCOMPAT, so there is no shadow stack to keep in step. */
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
#define COM_NO_UNWIND(buf)  (((_JUMP_BUFFER *)(buf))->Frame = 0)
#else
#define COM_NO_UNWIND(buf)  ((void)0)
#endif

static void     (*com_abort_func)(void *);
static void     *com_abort_arg;

static bool     com_errorEntered;
static char     com_errorMsg[MAXERRORMSG]; // from Com_Printf/Com_Error

static int      com_printEntered;

static qhandle_t    com_logFile;
static bool         com_logNewline;

static char     **com_argv;
static int      com_argc;

cvar_t  *z_perturb;

#if USE_DEBUG
cvar_t  *developer;
#endif
cvar_t  *timescale;
cvar_t  *fixedtime;
cvar_t  *dedicated;
cvar_t  *backdoor;
cvar_t  *com_version;

cvar_t  *logfile_enable;    // 1 = create new, 2 = append to existing
cvar_t  *logfile_flush;     // 1 = flush after each print
cvar_t  *logfile_name;
cvar_t  *logfile_prefix;

#if USE_CLIENT
cvar_t  *cl_running;
cvar_t  *cl_paused;
#endif
cvar_t  *sv_running;
cvar_t  *sv_paused;
cvar_t  *com_timedemo;
cvar_t  *com_date_format;
cvar_t  *com_time_format;
#if USE_DEBUG
cvar_t  *com_debug_break;
#endif
cvar_t  *com_fatal_error;

cvar_t  *allow_download;
cvar_t  *allow_download_players;
cvar_t  *allow_download_models;
cvar_t  *allow_download_sounds;
cvar_t  *allow_download_maps;
cvar_t  *allow_download_textures;
cvar_t  *allow_download_pics;
cvar_t  *allow_download_others;

cvar_t  *rcon_password;

extern cvar_t *fs_shareware;

const char  com_version_string[] =
    APPLICATION " " VERSION_STRING " " __DATE__ " " BUILDSTRING " " CPUSTRING;

unsigned    com_framenum;
unsigned    com_eventTime;
unsigned    com_localTime;
bool        com_initialized;
time_t      com_startTime;

uint64_t cpuprof_us[CPUPROF_COUNT];
uint64_t cpuprof_wait_us;
uint64_t cpuprof_detail_us[CPUPROF_DETAIL_COUNT];
uint32_t cpuprof_count[CPUPROF_COUNTER_COUNT];
cpuprof_frame_t cpuprof_last;
cpuprof_frame_t cpuprof_ring[CPUPROF_RING];

// cpuprof.h's FILES READ: the frame's first few by name, all of them counted
#define CPUPROF_MAX_FILES   6
static struct {
    char        path[64];       // the path's tail when it is longer
    int64_t     bytes;
    uint64_t    us;
} cpuprof_files[CPUPROF_MAX_FILES];
static int      cpuprof_num_files;
static uint64_t cpuprof_files_us;

void cpuprof_note_file(const char *path, int64_t bytes, uint64_t us)
{
    if (cpuprof_num_files < CPUPROF_MAX_FILES) {
        const size_t n = strlen(path), keep = sizeof(cpuprof_files[0].path) - 1;
        Q_strlcpy(cpuprof_files[cpuprof_num_files].path, n > keep ? path + n - keep : path,
                  sizeof(cpuprof_files[0].path));
        cpuprof_files[cpuprof_num_files].bytes = bytes;
        cpuprof_files[cpuprof_num_files].us = us;
    }
    cpuprof_num_files++;
    cpuprof_files_us += us;
}

size_t cpuprof_take_files(char *buf, size_t size)
{
    size_t len = 0;
    buf[0] = 0;
    if (cpuprof_num_files) {
        len = Q_scnprintf(buf, size, "%d files read, %.2f ms:", cpuprof_num_files, cpuprof_files_us * 1e-3);
        for (int i = 0; i < cpuprof_num_files && i < CPUPROF_MAX_FILES; i++)
            len += Q_scnprintf(buf + len, size - len, " %s (%lld KB, %.2f ms)", cpuprof_files[i].path,
                               (long long)(cpuprof_files[i].bytes / 1024), cpuprof_files[i].us * 1e-3);
        if (cpuprof_num_files > CPUPROF_MAX_FILES)
            len += Q_scnprintf(buf + len, size - len, " ...");
    }
    cpuprof_num_files = 0;
    cpuprof_files_us = 0;
    return len;
}

#if USE_CLIENT
cvar_t  *host_speeds;

// host_speeds times
unsigned    time_before_game;
unsigned    time_after_game;
unsigned    time_before_ref;
unsigned    time_after_ref;
#endif

/*
============================================================================

CLIENT / SERVER interactions

============================================================================
*/

static int          rd_target;
static char         *rd_buffer;
static size_t       rd_buffersize;
static size_t       rd_length;
static rdflush_t    rd_flush;

void Com_BeginRedirect(int target, char *buffer, size_t buffersize, rdflush_t flush)
{
    if (rd_target || !target || !buffer || !buffersize || !flush) {
        return;
    }
    rd_target = target;
    rd_buffer = buffer;
    rd_buffersize = buffersize;
    rd_flush = flush;
    rd_length = 0;
}

static void Com_AbortRedirect(void)
{
    rd_target = 0;
    rd_buffer = NULL;
    rd_buffersize = 0;
    rd_flush = NULL;
    rd_length = 0;
}

void Com_EndRedirect(void)
{
    if (!rd_target) {
        return;
    }
    rd_flush(rd_target, rd_buffer, rd_length);
    rd_target = 0;
    rd_buffer = NULL;
    rd_buffersize = 0;
    rd_flush = NULL;
    rd_length = 0;
}

static void Com_Redirect(const char *msg, size_t total)
{
    size_t length;

    while (total) {
        length = total;
        if (length > rd_buffersize) {
            length = rd_buffersize;
        }
        if (rd_length > rd_buffersize - length) {
            rd_flush(rd_target, rd_buffer, rd_length);
            rd_length = 0;
        }
        memcpy(rd_buffer + rd_length, msg, length);
        rd_length += length;
        msg += length;
        total -= length;
    }
}

static void logfile_close(void)
{
    if (!com_logFile) {
        return;
    }

    Com_Printf("Closing console log.\n");

    FS_CloseFile(com_logFile);
    com_logFile = 0;
}

static void logfile_open(void)
{
    char buffer[MAX_OSPATH];
    unsigned mode;
    qhandle_t f;

    mode = logfile_enable->integer > 1 ? FS_MODE_APPEND : FS_MODE_WRITE;
    if (logfile_flush->integer > 0) {
        if (logfile_flush->integer > 1) {
            mode |= FS_BUF_NONE;
        } else {
            mode |= FS_BUF_LINE;
        }
    }

    /* THE LAST RUN'S LOG KEPT (Matt, 2026-12-03: the game hung switching from
       D3D12 to Vulkan in Doom 3, and the relaunch wrote over the log that would
       have said where - not the first time). The first time this process writes
       the log anew, the one there now becomes <name>.prev.log. */
    static bool prev_kept;
    if (!prev_kept && (mode & FS_MODE_MASK) == FS_MODE_WRITE) {
        char cur[MAX_OSPATH], prev[MAX_OSPATH];
        prev_kept = true;
        if (Q_concat(cur, sizeof(cur), fs_gamedir, "/logs/", logfile_name->string, ".log") < sizeof(cur) &&
            Q_concat(prev, sizeof(prev), fs_gamedir, "/logs/", logfile_name->string, ".prev.log") < sizeof(prev)) {
            remove(prev);
            rename(cur, prev);
        }
    }

    f = FS_EasyOpenFile(buffer, sizeof(buffer), mode | FS_FLAG_TEXT,
                        "logs/", logfile_name->string, ".log");
    if (!f) {
        Cvar_Set("logfile", "0");
        return;
    }

    com_logFile = f;
    com_logNewline = true;
    Com_Printf("Logging console to %s\n", buffer);
}

static void logfile_enable_changed(cvar_t *self)
{
    logfile_close();
    if (self->integer) {
        logfile_open();
    }
}

static void logfile_param_changed(cvar_t *self)
{
    if (logfile_enable->integer) {
        logfile_close();
        logfile_open();
    }
}

size_t Com_FormatLocalTime(char *buffer, size_t size, const char *fmt)
{
    static struct tm cached_tm;
    static time_t cached_time;
    time_t now;
    struct tm *tm;
    size_t ret;

    if (!size)
        return 0;

    now = time(NULL);
    if (now == cached_time) {
        // avoid calling localtime() too often since it is not that cheap
        tm = &cached_tm;
    } else {
        tm = localtime(&now);
        if (!tm)
            goto fail;
        cached_time = now;
        cached_tm = *tm;
    }

    ret = strftime(buffer, size, fmt, tm);
    if (ret)
        return ret;
fail:
    buffer[0] = 0;
    return 0;
}

static void logfile_write(print_type_t type, const char *s)
{
    char text[MAXPRINTMSG];
    char buf[MAX_QPATH];
    char *p, *maxp;
    size_t len;
    int ret;
    int c;

    if (logfile_prefix->string[0]) {
        p = strchr(logfile_prefix->string, '@');
        if (p) {
            // expand it in place, hacky
            switch (type) {
            case PRINT_TALK:      *p = 'T'; break;
            case PRINT_DEVELOPER: *p = 'D'; break;
            case PRINT_WARNING:   *p = 'W'; break;
            case PRINT_ERROR:     *p = 'E'; break;
            case PRINT_NOTICE:    *p = 'N'; break;
            default:              *p = 'A'; break;
            }
        }
        len = Com_FormatLocalTime(buf, sizeof(buf), logfile_prefix->string);
        if (p) {
            *p = '@';
        }
    } else {
        len = 0;
    }

    p = text;
    maxp = text + sizeof(text) - 1;
    while (*s) {
        if (com_logNewline) {
            if (len > 0 && p + len < maxp) {
                memcpy(p, buf, len);
                p += len;
            }
            com_logNewline = false;
        }

        if (p == maxp) {
            break;
        }

        c = *s++;
        if (c == '\n') {
            com_logNewline = true;
        } else {
            c = Q_charascii(c);
        }

        *p++ = c;
    }
    *p = 0;

    len = p - text;
    ret = FS_Write(text, len, com_logFile);
    if (ret != len) {
        // zero handle BEFORE doing anything else to avoid recursion
        qhandle_t tmp = com_logFile;
        com_logFile = 0;
        FS_CloseFile(tmp);
        Com_EPrintf("Couldn't write console log: %s\n", Q_ErrorString(ret));
        Cvar_Set("logfile", "0");
    }
}

#ifndef _WIN32
/*
=============
Com_FlushLogs

When called from SIGHUP handler on UNIX-like systems,
will close and reopen logfile handle for rotation.
=============
*/
void Com_FlushLogs(void)
{
    if (logfile_enable) {
        logfile_enable_changed(logfile_enable);
    }
}
#endif

void Com_SetColor(color_index_t color)
{
    if (rd_target) {
        return;
    }
    Con_SetColor(color);
    Sys_SetConsoleColor(color);
}

void Com_SetLastError(const char *msg)
{
    if (msg) {
        Q_strlcpy(com_errorMsg, msg, sizeof(com_errorMsg));
    } else {
        strcpy(com_errorMsg, "No error");
    }
}

char *Com_GetLastError(void)
{
    return com_errorMsg;
}

/*
=============
Com_Printf

Both client and server can use this, and it will output
to the apropriate place.
=============
*/
void Com_LPrintf(print_type_t type, const char *fmt, ...)
{
    va_list     argptr;
    char        msg[MAXPRINTMSG];
    size_t      len;

    // may be entered recursively only once
    if (com_printEntered >= 2) {
        return;
    }

    com_printEntered++;

    va_start(argptr, fmt);
    len = Q_vscnprintf(msg, sizeof(msg), fmt, argptr);
    va_end(argptr);

    if (type == PRINT_ERROR && !com_errorEntered && len) {
        size_t errlen = min(len, sizeof(com_errorMsg) - 1);

        // save error msg
        memcpy(com_errorMsg, msg, errlen);
        com_errorMsg[errlen] = 0;

        // strip trailing '\n'
        if (com_errorMsg[errlen - 1] == '\n') {
            com_errorMsg[errlen - 1] = 0;
        }
    }

    if (rd_target) {
        Com_Redirect(msg, len);
    } else {
        switch (type) {
        case PRINT_TALK:
            Com_SetColor(COLOR_ALT);
            break;
        case PRINT_DEVELOPER:
            Com_SetColor(COLOR_GREEN);
            break;
        case PRINT_WARNING:
            Com_SetColor(COLOR_YELLOW);
            break;
        case PRINT_ERROR:
            Com_SetColor(COLOR_RED);
            break;
        case PRINT_NOTICE:
            Com_SetColor(COLOR_CYAN);
            break;
        default:
            break;
        }

        // graphical console
        Con_Print(msg);

        // debugging console
        Sys_ConsoleOutput(msg);

#ifdef _WIN32
		OutputDebugStringA(msg);
#endif

        // remote console
        //SV_ConsoleOutput(msg);

        // logfile
        if (com_logFile) {
            logfile_write(type, msg);
        }

        if (type) {
            Com_SetColor(COLOR_NONE);
        }
    }

    com_printEntered--;
}


/*
=============
Com_Error

Both client and server can use this, and it will
do the apropriate things.
=============
*/
void Com_Error(error_type_t code, const char *fmt, ...)
{
    char            msg[MAXERRORMSG];
    va_list         argptr;
    size_t          len;

    // may not be entered recursively
    if (com_errorEntered) {
#if USE_DEBUG
        if (com_debug_break && com_debug_break->integer) {
            Sys_DebugBreak();
        }
#endif
        Sys_Error("recursive error after: %s", com_errorMsg);
    }

    com_errorEntered = true;

    va_start(argptr, fmt);
    len = Q_vscnprintf(msg, sizeof(msg), fmt, argptr);
    va_end(argptr);

    // save error msg
    // can't print into it directly since it may
    // overlap with one of the arguments!
    memcpy(com_errorMsg, msg, len + 1);

    // fix up drity message buffers
    MSG_Init();

    // abort any console redirects
    Com_AbortRedirect();

    // call custom cleanup function if set
    if (com_abort_func) {
        com_abort_func(com_abort_arg);
        com_abort_func = NULL;
    }

    // reset Com_Printf recursion level
    com_printEntered = 0;

    if (code == ERR_DISCONNECT || code == ERR_RECONNECT) {
        Com_WPrintf("%s\n", com_errorMsg);
        SV_Shutdown(va("Server was killed: %s\n", com_errorMsg), code);
        CL_Disconnect(code);
        goto abort;
    }

#if USE_DEBUG
    if (com_debug_break && com_debug_break->integer) {
        Sys_DebugBreak();
    }
#endif

    // make otherwise non-fatal errors fatal
    if (com_fatal_error && com_fatal_error->integer) {
        code = ERR_FATAL;
    }

    if (code == ERR_DROP) {
        Com_EPrintf("********************\n"
                    "ERROR: %s\n"
                    "********************\n", com_errorMsg);
        SV_Shutdown(va("Server crashed: %s\n", com_errorMsg), ERR_DROP);
        CL_Disconnect(ERR_DROP);
        goto abort;
    }

    if (com_logFile) {
        FS_FPrintf(com_logFile, "FATAL: %s\n", com_errorMsg);
    }

    SV_Shutdown(va("Server fatal crashed: %s\n", com_errorMsg), ERR_FATAL);
    CL_Shutdown();
    NET_Shutdown();
    logfile_close();
    FS_Shutdown();

    Sys_Error("%s", com_errorMsg);
    // doesn't get there

abort:
    if (com_logFile) {
        FS_Flush(com_logFile);
    }
    com_errorEntered = false;
    longjmp(com_abortframe, -1);
}

void Com_AbortFunc(void (*func)(void *), void *arg)
{
    com_abort_func = func;
    com_abort_arg = arg;
}

#ifdef _WIN32
void Com_AbortFrame(void)
{
    longjmp(com_abortframe, -1);
}
#endif

/*
=============
Com_Quit

Both client and server can use this, and it will
do the apropriate things. This function never returns.
=============
*/
void Com_Quit(const char *reason, error_type_t type)
{
    char buffer[MAX_STRING_CHARS];
    char *what = type == ERR_RECONNECT ? "restarted" : "quit";

    if (reason && *reason) {
        Q_snprintf(buffer, sizeof(buffer),
                   "Server %s: %s\n", what, reason);
    } else {
        Q_snprintf(buffer, sizeof(buffer),
                   "Server %s\n", what);
    }

    /* SAY SO IN THE LOG. Every route out of the process ends here, and until
       this line the console log just stopped mid-sentence - "Shutting down
       OpenAL" and nothing else - whether the player typed "quit", the window
       was closed, or the exception filter caught a fault and bailed out
       without managing to write a crash report. Three very different events
       that looked identical afterwards, and the last one is the one worth
       knowing about. The callers name themselves in (reason). */
    Com_Printf("Com_Quit: %s\n", reason && *reason ? reason : "no reason given");

    SV_Shutdown(buffer, type);
    CL_Shutdown();
    NET_Shutdown();
    logfile_close();
    FS_Shutdown();

    Sys_Quit();
    // doesn't get there
}

static void Com_Quit_f(void)
{
    // Name the command AND where it came from, so the log line in Com_Quit
    // tells "quit" apart from the other callers that pass NULL - and tells a
    // player typing it apart from a menu item, a key binding running through
    // the console buffer, or a server stuffing it at us.
    static const char *const origin[] = {
        "stufftext", "rcon", "menu", "console", "command line", "code"
    };
    from_t from = Cmd_From();
    char buffer[MAX_STRING_CHARS];

    Q_snprintf(buffer, sizeof(buffer), "\"quit %s\" from %s", Cmd_Args(),
               from < q_countof(origin) ? origin[from] : "somewhere unknown");

    Com_Quit(buffer, ERR_DISCONNECT);
}

#if !USE_CLIENT
static void Com_Recycle_f(void)
{
    Com_Quit(Cmd_Args(), ERR_RECONNECT);
}
#endif

/*
==============================================================================

                        INIT / SHUTDOWN

==============================================================================
*/

size_t Com_Time_m(char *buffer, size_t size)
{
    return Com_FormatLocalTime(buffer, size, com_time_format->string);
}

static size_t Com_Date_m(char *buffer, size_t size)
{
    return Com_FormatLocalTime(buffer, size, com_date_format->string);
}

size_t Com_Uptime_m(char *buffer, size_t size)
{
    return Com_TimeDiff(buffer, size, &com_startTime, time(NULL));
}

size_t Com_UptimeLong_m(char *buffer, size_t size)
{
    return Com_TimeDiffLong(buffer, size, &com_startTime, time(NULL));
}

static size_t Com_Random_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%d", Q_rand() % 10);
}

static size_t Com_MapList_m(char *buffer, size_t size)
{
    int i, numFiles;
    void **list;
    size_t len, total = 0;

    list = FS_ListFiles("maps", ".bsp", FS_SEARCH_STRIPEXT, &numFiles);
    for (i = 0; i < numFiles && total < SIZE_MAX; i++) {
        len = strlen(list[i]);
        if (i)
            total++;
        total += len = min(len, SIZE_MAX - total);
        if (total < size) {
            if (i)
                *buffer++ = ' ';
            memcpy(buffer, list[i], len);
            buffer += len;
        }
    }
    if (size)
        *buffer = 0;

    FS_FreeList(list);
    return total;
}

static void Com_LastError_f(void)
{
    Com_Printf("%s\n", com_errorMsg);
}

void Com_Address_g(genctx_t *ctx)
{
    int i;
    cvar_t *var;

    for (i = 0; i < 1024; i++) {
        var = Cvar_FindVar(va("adr%d", i));
        if (!var) {
            break;
        }
        if (var->string[0]) {
            Prompt_AddMatch(ctx, var->string);
        }
    }
}

void Com_Generic_c(genctx_t *ctx, int argnum)
{
    xcompleter_t c;
    xgenerator_t g;
    cvar_t *var;
    char *s;

    // complete command, alias or cvar name
    if (!argnum) {
        Cmd_Command_g(ctx);
        Cvar_Variable_g(ctx);
        Cmd_Alias_g(ctx);
        return;
    }

    // protect against possible duplicates
    ctx->ignoredups = true;

    s = Cmd_Argv(ctx->argnum - argnum);

    // complete command argument or cvar value
    if ((c = Cmd_FindCompleter(s)) != NULL) {
        c(ctx, argnum);
    } else if (argnum == 1 && (var = Cvar_FindVar(s)) != NULL) {
        g = var->generator;
        if (g) {
            ctx->data = var;
            g(ctx);
        }
    }
}

#if USE_CLIENT
void Com_Color_g(genctx_t *ctx)
{
    int color;

    for (color = 0; color < 8; color++)
        Prompt_AddMatch(ctx, colorNames[color]);
}
#endif

/*
===============
STARTUP TIMES

Matt, 11-12: "is there any way to use more cpu threads or something to load the
exe faster". What to speed up is measured first: each part of start-up marks
when it is done (Com_StartupMark), and Qcommon_Init prints one line of them at
the end - from the process starting (the exe and its DLLs loading) to the
start-up action. Sys_Milliseconds needs Sys_Init's timer, so the first mark is
after it, and what came before is the process's own creation time. Later
marks - a vid_restart's renderer, say - are not kept.
===============
*/
#define MAX_STARTUP_MARKS   12

static struct {
    const char  *what;
    unsigned    time;
} com_startup_marks[MAX_STARTUP_MARKS];
static int      com_startup_count;
static bool     com_startup_done;
static unsigned com_startup_before;     // ms from the process starting to the first mark

void Com_StartupMark(const char *what)
{
    if (com_startup_done || com_startup_count == MAX_STARTUP_MARKS) {
        return;
    }
#ifdef _WIN32
    if (!com_startup_count) {
        FILETIME created, exited, kernel, user, now;
        if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
            GetSystemTimeAsFileTime(&now);
            ULARGE_INTEGER a = { .LowPart = created.dwLowDateTime, .HighPart = created.dwHighDateTime };
            ULARGE_INTEGER b = { .LowPart = now.dwLowDateTime, .HighPart = now.dwHighDateTime };
            if (b.QuadPart > a.QuadPart) {
                com_startup_before = (unsigned)((b.QuadPart - a.QuadPart) / 10000);  // 100 ns units
            }
        }
    }
#endif
    com_startup_marks[com_startup_count].what = what;
    com_startup_marks[com_startup_count].time = Sys_Milliseconds();
    com_startup_count++;
}

static void Com_PrintStartupTimes(void)
{
    char    line[MAX_STRING_CHARS];
    int     i;

    com_startup_done = true;
    if (com_startup_count < 2) {
        return;
    }

    Q_snprintf(line, sizeof(line), "Start-up: process to %s %u ms", com_startup_marks[0].what, com_startup_before);
    for (i = 1; i < com_startup_count; i++) {
        Q_strlcat(line, va(", %s %u", com_startup_marks[i].what,
                           com_startup_marks[i].time - com_startup_marks[i - 1].time), sizeof(line));
    }
    Com_Printf("%s; total %u ms\n", line,
               com_startup_before + com_startup_marks[com_startup_count - 1].time - com_startup_marks[0].time);
}

/*
===============
MAP LOAD TIMES

Matt, 11-12: the D3D12 renderer's map load is "a little bit slower than vulkan".
One line per map load, to compare the two: the server's spawn begins it (or the
client's precache, for a demo or a remote server), each part marks when it is
done, and the first frame that draws the world ends it. A mark made with no load
under way (a vid_restart's registration) is ignored; a load that never draws a
world (a cinematic) is simply begun again by the next one. Main thread only.
===============
*/
#define MAX_LOAD_MARKS  24

static struct {
    const char  *what;
    unsigned    time;
    uint64_t    vram;       // com_vram_usage's, 0 = no query
} com_load_marks[MAX_LOAD_MARKS];
static int      com_load_count;
static unsigned com_load_start;
static uint64_t com_load_vram_start;
static bool     com_load_active;

/* Matt, 11-13: "the game is using a lot more vram ... where is the vram budget
   all going?" Each mark also takes the process's video memory, so the load's
   second line says what each part of it added (the G-buffer, NGX's feature,
   Flow's warm-up, the textures) - and what the previous map's resources were
   still holding when this one began. d3d12_vram says the same during play. */
uint64_t (*com_vram_usage)(uint64_t *budget);
uint64_t com_load_vram_end;

static uint64_t com_load_vram(void)
{
    return com_vram_usage ? com_vram_usage(NULL) : 0;
}

void Com_LoadBegin(void)
{
    com_load_active = true;
    com_load_count = 0;
    com_load_start = Sys_Milliseconds();
    com_load_vram_start = com_load_vram();
}

bool Com_LoadActive(void)
{
    return com_load_active;
}

void Com_LoadMark(const char *what)
{
    if (!com_load_active) {
        return;
    }
    if (com_load_count == MAX_LOAD_MARKS) {
        // the last slot keeps the latest mark, so the total stays right
        com_load_count--;
    }
    com_load_marks[com_load_count].what = what;
    com_load_marks[com_load_count].time = Sys_Milliseconds();
    com_load_marks[com_load_count].vram = com_load_vram();
    com_load_count++;
}

void Com_LoadFinish(const char *what)
{
    char        line[MAX_STRING_CHARS];
    unsigned    prev;
    int         i;

    if (!com_load_active) {
        return;
    }
    Com_LoadMark(what);
    com_load_active = false;

    Q_strlcpy(line, "Map load:", sizeof(line));
    prev = com_load_start;
    for (i = 0; i < com_load_count; i++) {
        Q_strlcat(line, va("%s %s %u", i ? "," : "", com_load_marks[i].what,
                           com_load_marks[i].time - prev), sizeof(line));
        prev = com_load_marks[i].time;
    }
    Com_Printf("%s; total %u ms\n", line, prev - com_load_start);

    // the video memory each part added (or freed), when the renderer can say: only
    // parts that moved it by 16 MB or more, so the line names where it went
    uint64_t budget = 0;
    const uint64_t now = com_vram_usage ? com_vram_usage(&budget) : 0;
    com_load_vram_end = now;
    if (!now || !com_load_vram_start)
        return;
    Q_snprintf(line, sizeof(line), "Map load VRAM: %.2f GB at the start", com_load_vram_start / 1073741824.0);
    uint64_t vprev = com_load_vram_start;
    for (i = 0; i < com_load_count; i++) {
        const uint64_t v = com_load_marks[i].vram;
        if (!v)
            continue;
        const int64_t mb = ((int64_t)v - (int64_t)vprev) / (1024 * 1024);
        if (mb >= 16 || mb <= -16)
            Q_strlcat(line, va(", %s %+d MB", com_load_marks[i].what, (int)mb), sizeof(line));
        vprev = v;
    }
    Com_Printf("%s; now %.2f of %.2f GB budget\n", line, now / 1073741824.0, budget / 1073741824.0);
}

/*
===============
Com_AddEarlyCommands

Adds command line parameters as script statements.
Commands lead with a +, and continue until another +

Set commands are added early, so they are guaranteed to be set before
the client and server initialize for the first time.

So is "+game <dir>", as "+set game <dir>". Run late it started everything in
baseq2 first - its configs, the renderer, sound - and then switched: the
filesystem restart took the renderer down and up again, and the new gamedir's
own q2config.cfg, differing from baseq2's, set off a vid_restart and a sound
restart on top. "q2rtx +game rerelease" (rerelease.bat) brought the renderer
up three times, two of them Vulkan that D3D12 then replaced (Matt, 11-12:
"it loads the baseq2 game then vid_restarts to rerelease"). Only with a single
directory after it - "+game" alone prints the value, late as before.

Other commands are added late, after all initialization is complete.
===============
*/
static void Com_AddEarlyCommands(bool clear)
{
    int     i;
    char    *s;

    for (i = 1; i < com_argc; i++) {
        s = com_argv[i];
        if (!s) {
            continue;
        }
        if (!strcmp(s, "+game")) {
            if (i + 1 < com_argc && com_argv[i + 1] && com_argv[i + 1][0] != '+' &&
                (i + 2 >= com_argc || !com_argv[i + 2] || com_argv[i + 2][0] == '+')) {
                // baseq2 is "" to the filesystem (fs_game_changed resets it),
                // so the second pass does not find it changed and restart
                Cvar_SetEx("game", Q_stricmp(com_argv[i + 1], BASEGAME) ? com_argv[i + 1] : "", FROM_CMDLINE);
                if (clear) {
                    com_argv[i] = com_argv[i + 1] = NULL;
                }
                i += 1;
            }
            continue;
        }
        if (strcmp(s, "+set")) {
            continue;
        }
        if (i + 2 >= com_argc) {
            Com_Printf("Usage: +set <variable> <value>\n");
            com_argc = i;
            break;
        }
        Cvar_SetEx(com_argv[i + 1], com_argv[i + 2], FROM_CMDLINE);
        if (clear) {
            com_argv[i] = com_argv[i + 1] = com_argv[i + 2] = NULL;
        }
        i += 2;
    }
}

/*
=================
Com_AddLateCommands

Adds command line parameters as script statements
Commands lead with a + and continue until another +

Returns true if any late commands were added, which
will keep the demoloop from immediately starting

Assumes +set commands are already filtered out
=================
*/
static bool Com_AddLateCommands(void)
{
    int     i;
    char    *s;
    bool    ret = false;

    for (i = 1; i < com_argc; i++) {
        s = com_argv[i];
        if (!s) {
            continue;
        }
        if (*s == '+') {
            if (ret) {
                Cbuf_AddText(&cmd_buffer, "\n");
            }
            s++;
        } else if (ret) {
            Cbuf_AddText(&cmd_buffer, " ");
        }
        Cbuf_AddText(&cmd_buffer, s);
        ret = true;
    }

    if (ret) {
        Cbuf_AddText(&cmd_buffer, "\n");
        Cbuf_Execute(&cmd_buffer);
    }

    return ret;
}

void Com_AddConfigFile(const char *name, unsigned flags)
{
    int ret;

    ret = Cmd_ExecuteFile(name, flags);
    if (ret == Q_ERR_SUCCESS) {
        Cbuf_Execute(&cmd_buffer);
    } else if (ret != Q_ERR(ENOENT)) {
        Com_WPrintf("Couldn't exec %s: %s\n", name, Q_ErrorString(ret));
    }
}

/*
=================
Com_StartAttractLoop

NO client_start ANYWHERE: play the attract loop - the id Software logo, then
the demos - the way the original game did.

No shipped config defines client_start, neither pak's default.cfg nor this
port's q2rtx.cfg, so without this a stock install went straight to the menu
and the intro only ever appeared on a machine with a hand-written
autoexec.cfg. This is only the fallback: any client_start a player defines
wins, and an empty one ('alias client_start ""') switches the loop off.

idlog.cin is the original out of baseq2 (the remaster has no .ogv of it); a
missing one is skipped and the demos still start. The "set nextserver" has to
come AFTER the map command, which clears it, and the last demo points back at
the first DEMO, so the logo plays once per launch. The rerelease adds the
Ground Zero (rdemo*) and Reckoning (xdemo*) demos.

QUAKE 1'S DEMOS join them when Quake 1's data is installed (fs_quake1_<episode>,
files.c): each episode's own, as its quake.rc's startdemos listed them, played
by the server on their maps ("q1demo", server/commands.c; baseq2 g_q1demo.c).
Without the data none of them is listed, and the loop is Quake II's alone.

TEAM ARENA'S TWO DEMOS (MPDEMO1 and MPDEMO2, CTF on mpteam1 and mpteam3) join
too when its data is installed (fs_quake3_ta): Quake III demos played by the
server on their arenas ("q3demo", server/commands.c; baseq2 g_q3demo.c).
QUAKE III ARENA'S OWN join with its data (fs_quake3; Matt, 2026-12-08: "make
all the demos work and add them to the demo rotation in the attract mode ...
if they are Id Software demos"): baseq3's demo000 (q3dm15) and demo001
(q3tourney6_ctf), recorded by 1.25 (protocol 46), demo127 (q3dm6, 1.27) and
four (q3dm6, 1.29: pak8's four.dm_68 is pak6's four.dm_66 byte for byte, so
only one of them), and pak0's demo001.dm3 (q3dm7) and demo002.dm3 (q3dm1),
the retail release's own (1.09, protocol 43).

EVERY DEMO (cl_attract_all, default 0, Screen Setup; Matt, 2026-12-08: "an
option somewhere to include all demos (including user made) in the attract
mode random demo list"): on top of those, every demo the game can find - a
.dm2 in demos/ (the players' own "record"s among them), a Quake III .dm_* in
baseq3's demos/, a loose Quake 1 .dem in id1 or an add-on's directory. The
list is made again when the setting changes, from the next demo. A demo that
won't start - a Quake III or Quake 1 one whose map isn't there, or one this
can't read - is left out from then on and the next one plays instead, so a
player's odd file can't stop the loop.

Only demos that are actually installed join the loop, and with none at all
the logo is skipped too and the player stays on the main menu. A player on
the shareware demo data had no .dm2 files: there "demo demo1.dm2" failed, the
"popmenu" after it closed the menu anyway, and they were left at the console.

ORDER (cl_attract_random, default 1). The loop opens on one demo of each
game, Quake II, then Quake, then Quake III (Matt, 2026-11-26: "plays the
quake2 demo quake 1 demo then quake3 demo ... then the rest are random"):
demo1, then Quake's own first demo (id1's demo1.dem, or the first Quake demo
installed), then Team Arena's MPDEMO1 (or MPDEMO2 alone). A game that isn't
installed is left out of the openers, and the next one moves up. After that
it picks at random, the way the remaster does. Random is a shuffle, not a
dice roll: after demo X, every OTHER demo plays once in a random order before
X can come round again, so nothing repeats back to back and nothing goes
missing for a long stretch; the first round leaves out the openers too.
cl_attract_random 0 plays the rest in list order instead. Each demo's nextserver
is the attract_next command rather than a fixed alias chain, so the cvar is
read every time a demo ends and flipping it takes effect on the next one.
=================
*/
#if USE_CLIENT
#define MAX_ATTRACT_DEMOS   256

static cvar_t      *cl_attract_random;
static cvar_t      *cl_attract_all;     // every demo installed, players' own too, not just id's
static cvar_t      *cl_attract_logo;    // the id logo the last launch opened on (Com_StartAttractLoop)
// a .dm2's name, a Quake 1 demo's path ("id1/<episode>/..."), a Quake III
// one's ("baseq3/demos/...", Team Arena's "missionpack/demos/...")
static char         attract_demos[MAX_ATTRACT_DEMOS][MAX_QPATH];
static bool         attract_failed[MAX_ATTRACT_DEMOS];  // wouldn't start: left out from then on
static int          attract_count;
static int          attract_all_built = -1;    // cl_attract_all the list was made with
static int          attract_last = -1;  // demo playing now, -1 = still the logo
static int          attract_bag[MAX_ATTRACT_DEMOS];
static int          attract_bag_left;
static int          attract_openers[3]; // each game's first demo - Quake II, Quake, Quake III - those installed
static int          attract_num_openers;
static int          attract_played;     // demos started since the logo

static bool Com_AttractIsOpener(int index)
{
    int i;

    for (i = 0; i < attract_num_openers; i++) {
        if (attract_openers[i] == index)
            return true;
    }
    return false;
}

// Next pick of the shuffle: everything except the demo that just played, in
// a random order. The first round leaves out the openers too, the demos the
// loop just started with.
static int Com_AttractShuffle(void)
{
    int i, j, t;

    if (!attract_bag_left) {
        const bool first_round = attract_played <= attract_num_openers;

        for (i = 0; i < attract_count; i++) {
            if (i != attract_last && !attract_failed[i] && !(first_round && Com_AttractIsOpener(i)))
                attract_bag[attract_bag_left++] = i;
        }
        if (!attract_bag_left) {    // just the openers installed
            for (i = 0; i < attract_count; i++) {
                if (i != attract_last && !attract_failed[i])
                    attract_bag[attract_bag_left++] = i;
            }
        }
        if (!attract_bag_left)      // just the one playing now
            return attract_last >= 0 && !attract_failed[attract_last] ? attract_last : -1;
        for (i = attract_bag_left - 1; i > 0; i--) {
            j = Q_rand_uniform(i + 1);
            t = attract_bag[i];
            attract_bag[i] = attract_bag[j];
            attract_bag[j] = t;
        }
    }

    return attract_bag[--attract_bag_left];
}

// the next demo to try, -1 for none left
static int Com_AttractPick(void)
{
    int i, next;

    while (attract_played < attract_num_openers) {
        next = attract_openers[attract_played]; // one of each game first: Quake II, Quake, Quake III
        if (!attract_failed[next])
            return next;
        attract_played++;
    }
    if (cl_attract_random->integer && attract_count > 1)
        return Com_AttractShuffle();

    attract_bag_left = 0;   // turning random back on starts a fresh round
    for (i = 1; i <= attract_count; i++) {
        next = (attract_last + i) % attract_count;
        if (next >= 0 && !attract_failed[next])
            return next;
    }
    return -1;
}

// demo (index) started: false = it can't be played. A Quake 1 or Quake III
// one is started here, so it is known at once; the "set nextserver" comes
// after its map, which clears nextserver (SV_ParseMapCmd)
static bool Com_AttractPlay(int index)
{
    const char *demo = attract_demos[index];

    if (!Q_strncasecmp(demo, "id1/", 4)) {
        if (!SV_PlayQ1Demo(demo))
            return false;
    } else if (!Q_strncasecmp(demo, "missionpack/", 12) || !Q_strncasecmp(demo, "baseq3/", 7)) {
        if (!SV_PlayQ3Demo(demo))
            return false;
    } else {
        Cbuf_InsertText(&cmd_buffer, va("demo %s.dm2; popmenu; set nextserver attract_next\n", demo));
        return true;
    }
    Cbuf_InsertText(&cmd_buffer, "popmenu; set nextserver attract_next\n");
    return true;
}

static void Com_AttractBuildList(void);

static void Com_AttractNext_f(void)
{
    int next, tries;

    if (!attract_count) {
        Com_Printf("The attract loop is not running.\n");
        return;
    }

    // the "every demo" setting changed: the list again, without the openers
    if (cl_attract_all->integer != attract_all_built) {
        Com_AttractBuildList();
        attract_last = -1;
        attract_bag_left = 0;
        attract_played = max(attract_played, attract_num_openers);
        if (!attract_count) {
            Com_Printf("No demos installed: the attract loop stops.\n");
            return;
        }
    }

    for (tries = 0; tries < attract_count; tries++) {
        next = Com_AttractPick();
        if (next < 0)
            break;
        attract_last = next;
        attract_played++;
        if (Com_AttractPlay(next))
            return;
        Com_Printf("Attract loop: skipping %s from now on\n", attract_demos[next]);
        attract_failed[next] = true;
    }
    Com_Printf("The attract loop has no demo it can play.\n");
}

// a demo for the loop, once
static void Com_AttractAdd(const char *name)
{
    int i;

    if (attract_count >= MAX_ATTRACT_DEMOS || strlen(name) >= MAX_QPATH)
        return;
    for (i = 0; i < attract_count; i++) {
        if (!Q_stricmp(attract_demos[i], name))
            return;
    }
    Q_strlcpy(attract_demos[attract_count], name, MAX_QPATH);
    attract_failed[attract_count] = false;
    attract_count++;
}

// this Quake III demo is listed already, from whichever pak: demos/MPDEMO1
// is Team Arena's, and four.dm_68 is four.dm_66 - the same name in any
// version from 1.29 (protocol 66) on. demo001.dm3 (1.09) and demo001.dm_48
// (1.25) are two different matches
static bool Com_AttractHasQuake3(const char *path)
{
    char stem[MAX_QPATH], other[MAX_QPATH];
    int i, protocol = Q3Huff_DemoProtocol(path);

    COM_StripExtension(stem, COM_SkipPath(path), sizeof(stem));
    for (i = 0; i < attract_count; i++) {
        int theirs;

        if (Q_strncasecmp(attract_demos[i], "baseq3/", 7) &&
            Q_strncasecmp(attract_demos[i], "missionpack/", 12))
            continue;
        COM_StripExtension(other, COM_SkipPath(attract_demos[i]), sizeof(other));
        if (Q_stricmp(stem, other))
            continue;
        theirs = Q3Huff_DemoProtocol(attract_demos[i]);
        if (theirs == protocol || (theirs >= Q3HUFF_PROTOCOL && protocol >= Q3HUFF_PROTOCOL))
            return true;
    }
    return false;
}

static void Com_AttractAddQuake3(const char *path)
{
    if (!Com_AttractHasQuake3(path) && FS_FileExists(path))
        Com_AttractAdd(path);
}

// EVERY DEMO (cl_attract_all): the rest the game can find, one directory deep
static void Com_AttractAddAll(void)
{
    static const char *const quake1_episodes[] = {
        "id1", "hipnotic", "rogue", "dopa", "mg1", "mg3", "ctf"
    };
    char path[MAX_QPATH], stem[MAX_QPATH];
    void **list;
    int i, j, n;

    // Quake II's: a .dm2 in demos/ - the remaster's, a mod's, the players' own
    list = FS_ListFiles("demos", ".dm2", 0, &n);
    for (i = 0; i < n; i++) {
        if (Q_snprintf(path, sizeof(path), "demos/%s", (char *)list[i]) >= sizeof(path) ||
            !FS_FileExists(path))
            continue;
        COM_StripExtension(stem, (char *)list[i], sizeof(stem));
        Com_AttractAdd(stem);
    }
    FS_FreeList(list);

    // Quake III's, any version this reads (q3huff.h, g_q3demo.c)
    if (Cvar_VariableInteger("fs_quake3")) {
        list = FS_ListFiles("demos", ".dm3;.dm_45;.dm_46;.dm_48;.dm_66;.dm_67;.dm_68;.dm_71", 0, &n);
        for (i = 0; i < n; i++) {
            if (Q_snprintf(path, sizeof(path), "baseq3/demos/%s", (char *)list[i]) < sizeof(path))
                Com_AttractAddQuake3(path);
        }
        FS_FreeList(list);
    }

    // Quake 1's loose ones: <basedir>/id1/<name>.dem, an add-on's in
    // <basedir>/id1/<episode>/ (its paks' are id's, listed already)
    for (j = 0; j < (int)q_countof(quake1_episodes); j++) {
        if (!Cvar_VariableInteger(va("fs_quake1_%s", quake1_episodes[j])))
            continue;
        list = FS_ListFiles(strcmp(quake1_episodes[j], "id1") ? quake1_episodes[j] : "",
                            ".dem", FS_TYPE_REAL, &n);
        for (i = 0; i < n; i++) {
            if (Q_snprintf(path, sizeof(path), "id1/%s/%s", quake1_episodes[j],
                           (char *)list[i]) < sizeof(path) && FS_FileExists(path))
                Com_AttractAdd(path);
        }
        FS_FreeList(list);
    }
}

// the demos installed, and each game's opener
static void Com_AttractBuildList(void)
{
    static const char *const base_demos[] = {
        "demo1", "demo2"
    };
    static const char *const rerelease_demos[] = {
        "demo1", "demo2", "rdemo1", "rdemo2", "xdemo1", "xdemo2", "xdemo3"
    };
    static const char *const quake1_demos[] = {
        "id1/id1/demo1.dem", "id1/id1/demo2.dem", "id1/id1/demo3.dem",
        "id1/hipnotic/hipdemo1.dem", "id1/hipnotic/hipdemo2.dem",
        "id1/hipnotic/hipdemo3.dem", "id1/hipnotic/hipdemo4.dem",
        "id1/rogue/demo1.dem", "id1/rogue/demo2.dem",
        "id1/dopa/demo1.dem", "id1/dopa/demo2.dem", "id1/dopa/demo3.dem"
    };
    // the two CTF matches Team Arena's menu played (mpteam1, mpteam3)
    static const char *const team_arena_demos[] = {
        "missionpack/demos/MPDEMO1.dm_48", "missionpack/demos/MPDEMO2.dm_48"
    };
    // Quake III Arena's own (baseq3 pak0, pak4, pak5, pak8 / pak6):
    // four.dm_66 only without pak8's identical four.dm_68 (Com_AttractHasQuake3)
    static const char *const quake3_demos[] = {
        "baseq3/demos/demo001.dm3", "baseq3/demos/demo002.dm3",
        "baseq3/demos/demo000.dm_48", "baseq3/demos/demo001.dm_48",
        "baseq3/demos/demo127.dm_48", "baseq3/demos/four.dm_68", "baseq3/demos/four.dm_66"
    };
    const char *const *demos = base_demos;
    int num_demos = q_countof(base_demos);
    char path[MAX_QPATH];
    int i, first;

    /* THE ARCADE MACHINE'S LOOP (client/arcade.c): its one game's own demos,
       no add-on's - Quake II's demo1 and demo2, Quake's id1 three (Matt,
       2026-12-08: "Quake1 and Quake2 (no expansion) stock demos") */
    const int arcade = CL_ArcadeChild();   // 1 Quake, 2 Quake II, 3 both
    if (arcade) {
        attract_count = 0;
        attract_num_openers = 0;
        attract_all_built = cl_attract_all->integer;
        if (arcade == 2 || arcade == 3) {
            for (i = 0; i < (int)q_countof(base_demos); i++) {
                Q_snprintf(path, sizeof(path), "demos/%s.dm2", base_demos[i]);
                if (FS_FileExists(path))
                    Com_AttractAdd(base_demos[i]);
            }
        }
        if (arcade == 1 || arcade == 3) {
            for (i = 0; i < 3; i++) {
                if (Cvar_VariableInteger("fs_quake1_id1") && FS_FileExists(quake1_demos[i]))
                    Com_AttractAdd(quake1_demos[i]);
            }
        }
        // both games' shuffled, none first (Matt, 2026-12-09: "can just play randomly")
        if (attract_count && arcade != 3)
            attract_openers[attract_num_openers++] = 0;
        return;
    }

    if (Cvar_VariableInteger("fs_rerelease")) {
        demos = rerelease_demos;
        num_demos = q_countof(rerelease_demos);
    }

    attract_count = 0;
    attract_num_openers = 0;
    attract_all_built = cl_attract_all->integer;
    for (i = 0; i < num_demos; i++) {
        Q_snprintf(path, sizeof(path), "demos/%s.dm2", demos[i]);
        if (FS_FileExists(path))
            Com_AttractAdd(demos[i]);
    }
    if (attract_count > 0)
        attract_openers[attract_num_openers++] = 0;     // demo1

    // Quake 1's, an episode's only with that episode installed: "id1/rogue/"
    // would find id1's own demo1.dem without it
    first = attract_count;
    for (i = 0; i < (int)q_countof(quake1_demos); i++) {
        char episode[16];
        const char *s = quake1_demos[i] + 4;
        size_t n = strchr(s, '/') - s;
        memcpy(episode, s, n);
        episode[n] = 0;
        if (Cvar_VariableInteger(va("fs_quake1_%s", episode)) && FS_FileExists(quake1_demos[i]))
            Com_AttractAdd(quake1_demos[i]);
    }
    if (attract_count > first)
        attract_openers[attract_num_openers++] = first; // Quake's first demo

    // Team Arena's, with its data (fs_quake3_ta): "missionpack/" reads its
    // paks only; then Quake III Arena's own ("baseq3/" its paths only). Team
    // Arena's MPDEMO1 stays Quake III's opener, as before Arena's joined
    first = attract_count;
    if (Cvar_VariableInteger("fs_quake3") && Cvar_VariableInteger("fs_quake3_ta")) {
        for (i = 0; i < (int)q_countof(team_arena_demos); i++) {
            if (FS_FileExists(team_arena_demos[i]))
                Com_AttractAdd(team_arena_demos[i]);
        }
    }
    if (Cvar_VariableInteger("fs_quake3")) {
        for (i = 0; i < (int)q_countof(quake3_demos); i++)
            Com_AttractAddQuake3(quake3_demos[i]);
    }
    if (attract_count > first)
        attract_openers[attract_num_openers++] = first; // Quake III's first demo

    if (cl_attract_all->integer)
        Com_AttractAddAll();
}

// started: false = no demos installed. now = at start-up, run at once;
// otherwise (the attract command) next in the command buffer
static bool Com_StartAttractLoop(bool now)
{
    int i;

    attract_last = -1;
    attract_bag_left = 0;
    attract_played = 0;
    Com_AttractBuildList();

    if (!attract_count) {
        Com_DPrintf("No demos installed, skipping the attract loop\n");
        return false;
    }

    // the arcade machine's (client/arcade.c): straight to its demos, no logo
    if (CL_ArcadeChild()) {
        if (!now) {
            Cbuf_InsertText(&cmd_buffer, "attract_next\n");
            return true;
        }
        Cbuf_AddText(&cmd_buffer, "attract_next\n");
        Cbuf_Execute(&cmd_buffer);
        return true;
    }

    /* THE LOGO: one of the id logos installed, at random - Quake II's
       idlog.cin, Quake III Arena's video/idlogo.RoQ (fs_quake3), Doom 3's
       video/idlogo.roq (fs_doom3) - and never the one the last launch opened
       on while there is another (cl_attract_logo, archived). Matt, 2026-12-02:
       "randomize it with the quake2 intro cinematic ... if the doom3 content
       is there"; 2026-12-03: "I have been seeing the doom3 id intro every time
       so far. It should be randomized between which ever ones are available
       (quake2, Quake3, Doom3)". (The 12-02 coin toss was fair - a simulated
       400 launches came up 52% heads - just a run of Doom 3's.) Doom 3's
       engine no longer plays its own when its menu is picked (client/doom3.c
       d3_start). The client plays them (cin.c); a .roq other than Doom 3's
       plays with its own sound, as Quake III played it. With none installed,
       idlog.cin is still asked for and skipped as a missing one always was. */
    static const struct {
        const char *cvar;   // the game's data installed, or NULL
        const char *file;   // what has to be there
        const char *map;    // "map <this>"
    } logos[] = {
        { NULL,        "video/idlog.cin",         "idlog.cin" },                // Quake II
        { "fs_quake3", "baseq3/video/idlogo.roq", "baseq3/video/idlogo.roq" },  // Quake III Arena
        { "fs_doom3",  "doom3/video/idlogo.roq",  "doom3/video/idlogo.roq" },   // Doom 3
    };
    const char *installed[q_countof(logos)];
    const char *logo = "idlog.cin";
    int num_installed = 0, num_fresh = 0;

    for (i = 0; i < (int)q_countof(logos); i++) {
        if (logos[i].cvar && !Cvar_VariableInteger(logos[i].cvar))
            continue;
        if (FS_FileExists(logos[i].file))
            installed[num_installed++] = logos[i].map;
    }
    // the ones the last launch didn't open on (kept in place: num_fresh <= i)
    for (i = 0; i < num_installed; i++) {
        if (Q_stricmp(installed[i], cl_attract_logo->string))
            installed[num_fresh++] = installed[i];
    }
    if (num_fresh)
        logo = installed[Q_rand_uniform(num_fresh)];
    else if (num_installed)
        logo = installed[0];    // the only one there is
    Cvar_Set("cl_attract_logo", logo);

    if (!now) {
        Cbuf_InsertText(&cmd_buffer, va("map %s; set nextserver attract_next\n", logo));
        return true;
    }
    Cbuf_AddText(&cmd_buffer, va("map %s; set nextserver attract_next\n", logo));
    Cbuf_Execute(&cmd_buffer);
    return true;
}

/*
"attract": the attract loop from its start again - the logo, then the demos,
the openers first - wherever the player is. Doom 3's QUIT CURRENT GAME and
EXIT come back to it (client/doom3.c; Matt, 2026-12-02: "Exit game in the
doom menu should have restarted the attract mode"). With no demos installed
a game that is up is left for the main menu instead.
*/
static void Com_Attract_f(void)
{
    if (!Com_StartAttractLoop(false))
        Cbuf_InsertText(&cmd_buffer, "disconnect\n");
}
#endif

/*
=================
Qcommon_Init
=================
*/
void Qcommon_Init(int argc, char **argv)
{
    bool late_commands;

    if (setjmp(com_abortframe))
        Sys_Error("Error during initialization: %s", com_errorMsg);
    COM_NO_UNWIND(com_abortframe);

    com_argc = argc;
    com_argv = argv;

    Com_SetLastError(NULL);

    Q_srand(time(NULL));

    // prepare enough of the subsystems to handle
    // cvar and command buffer management
    Z_Init();
    Hunk_Init();
    MSG_Init();
    Cbuf_Init();
    Cmd_Init();
    Cvar_Init();
    Key_Init();
    Prompt_Init();
    Con_Init();

    //
    // init commands and vars
    //
    z_perturb = Cvar_Get("z_perturb", "0", 0);
#if USE_CLIENT
    host_speeds = Cvar_Get("host_speeds", "0", 0);
#endif
#if USE_DEBUG
    developer = Cvar_Get("developer", "0", 0);
#endif
    timescale = Cvar_Get("timescale", "1", CVAR_CHEAT);
    fixedtime = Cvar_Get("fixedtime", "0", CVAR_CHEAT);
    logfile_enable = Cvar_Get("logfile", "1", 0);
    logfile_flush = Cvar_Get("logfile_flush", "1", 0);
    logfile_name = Cvar_Get("logfile_name", "console", 0);
    logfile_prefix = Cvar_Get("logfile_prefix", "[%Y-%m-%d %H:%M] ", 0);
#if USE_CLIENT
    dedicated = Cvar_Get("dedicated", "0", CVAR_NOSET);
	backdoor = Cvar_Get("backdoor", "0", CVAR_ARCHIVE);
    cl_running = Cvar_Get("cl_running", "0", CVAR_ROM);
    cl_paused = Cvar_Get("cl_paused", "0", CVAR_ROM);
    cl_attract_random = Cvar_Get("cl_attract_random", "1", CVAR_ARCHIVE);
    cl_attract_all = Cvar_Get("cl_attract_all", "0", CVAR_ARCHIVE);
    cl_attract_logo = Cvar_Get("cl_attract_logo", "", CVAR_ARCHIVE);
    Cmd_AddCommand("attract_next", Com_AttractNext_f);
    Cmd_AddCommand("attract", Com_Attract_f);
#else
    dedicated = Cvar_Get("dedicated", "1", CVAR_ROM);
#endif
    sv_running = Cvar_Get("sv_running", "0", CVAR_ROM);
    sv_paused = Cvar_Get("sv_paused", "0", CVAR_ROM);
    com_timedemo = Cvar_Get("timedemo", "0", CVAR_CHEAT);
    com_date_format = Cvar_Get("com_date_format", "%Y-%m-%d", 0);
#ifdef _WIN32
    com_time_format = Cvar_Get("com_time_format", "%H.%M", 0);
#else
    com_time_format = Cvar_Get("com_time_format", "%H:%M", 0);
#endif
#if USE_DEBUG
    com_debug_break = Cvar_Get("com_debug_break", "0", 0);
#endif
    com_fatal_error = Cvar_Get("com_fatal_error", "0", 0);
    com_version = Cvar_Get("version", com_version_string, CVAR_SERVERINFO | CVAR_USERINFO | CVAR_ROM);

    allow_download = Cvar_Get("allow_download", COM_DEDICATED ? "0" : "1", CVAR_ARCHIVE);
    allow_download_players = Cvar_Get("allow_download_players", "1", CVAR_ARCHIVE);
    allow_download_models = Cvar_Get("allow_download_models", "1", CVAR_ARCHIVE);
    allow_download_sounds = Cvar_Get("allow_download_sounds", "1", CVAR_ARCHIVE);
    allow_download_maps = Cvar_Get("allow_download_maps", "1", CVAR_ARCHIVE);
    allow_download_textures = Cvar_Get("allow_download_textures", "1", CVAR_ARCHIVE);
    allow_download_pics = Cvar_Get("allow_download_pics", "1", CVAR_ARCHIVE);
    allow_download_others = Cvar_Get("allow_download_others", "0", 0);

    rcon_password = Cvar_Get("rcon_password", "", CVAR_PRIVATE);

    Cmd_AddCommand("z_stats", Z_Stats_f);

    //Cmd_AddCommand("setenv", Com_Setenv_f);

    Cmd_AddMacro("com_date", Com_Date_m);
    Cmd_AddMacro("com_time", Com_Time_m);
    Cmd_AddMacro("com_uptime", Com_Uptime_m);
    Cmd_AddMacro("com_uptime_long", Com_UptimeLong_m);
    Cmd_AddMacro("random", Com_Random_m);
    Cmd_AddMacro("com_maplist", Com_MapList_m);

    // add any system-wide configuration files
    Sys_AddDefaultConfig();

    // we need to add the early commands twice, because
    // a basedir or cddir needs to be set before execing
    // config files, but we want other parms to override
    // the settings of the config files
    Com_AddEarlyCommands(false);

    Sys_Init();
    Com_StartupMark("Sys_Init");

    Sys_RunConsole();

    FS_Init();
    Com_StartupMark("filesystem");

    Sys_RunConsole();

    // no longer allow CVAR_NOSET modifications
    com_initialized = true;

    // after FS is initialized, open logfile
    logfile_enable->changed = logfile_enable_changed;
    logfile_flush->changed = logfile_param_changed;
    logfile_name->changed = logfile_param_changed;
    logfile_enable_changed(logfile_enable);

    // execute configs: default.cfg and q2rtx.cfg may come from the packfile, but config.cfg
    // and autoexec.cfg must be real files within the game directory
	Com_AddConfigFile(COM_DEFAULT_CFG, 0);
	Com_AddConfigFile(COM_Q2RTX_CFG, 0);
    Com_AddConfigFile(COM_CONFIG_CFG, FS_TYPE_REAL | FS_PATH_GAME);
    Com_AddConfigFile(COM_AUTOEXEC_CFG, FS_TYPE_REAL | FS_PATH_GAME);
    Com_AddConfigFile(COM_POSTEXEC_CFG, FS_TYPE_REAL);

    Com_AddEarlyCommands(true);
    Com_StartupMark("configs");

    Cmd_AddCommand("lasterror", Com_LastError_f);

    Cmd_AddCommand("quit", Com_Quit_f);
#if !USE_CLIENT
    Cmd_AddCommand("recycle", Com_Recycle_f);
#endif

    // Print the engine version early so that it's definitely included in the console log.
    // The log file is opened during the execution of one of the config files above.
    Com_LPrintf(PRINT_NOTICE, "\nEngine version: " MOD_NAME " " MOD_LONG_VERSION_STRING ", built on " __DATE__ "\n\n");

    Netchan_Init();
    NET_Init();
    BSP_Init();
    CM_Init();
    Q3Shader_Init();
    D3Material_Init();
    D3Model_Init();
    SV_Init();
    Com_StartupMark("server");
    CL_Init();
    Com_StartupMark("client");    // after CL_Init's own renderer and sound marks
    TST_Init();

    Sys_RunConsole();

    // add + commands from command line
    late_commands = Com_AddLateCommands();
    if (late_commands) {
        // the user asked for something explicit
        // so drop the loading plaque
        SCR_EndLoadingPlaque();
    }

    // A + command can leave a renderer restart pending: one that changes the
    // gamedir late ("+set game" is early, and "+game <dir>" with it now - see
    // Com_AddEarlyCommands) re-execs the new gamedir's default.cfg/q2rtx.cfg/
    // q2config.cfg, and every gamedir keeps its own copy of the last one, so a
    // CVAR_FILES or CVAR_REFRESH cvar that has drifted between them really does
    // change here.
    // Do it NOW, with nothing loaded. Left pending it fires on the first frame
    // instead - by which time client_start below has already started the
    // attract-loop demo, and the device is torn down mid-demo.
    CL_ApplyPendingRestart();
    Com_StartupMark("commands");

    // Run the start-up action. A dedicated server keeps the original rule -
    // any + command counts as the user having asked for something. The client
    // instead asks whether anything actually STARTED, because a command line
    // can contain + commands that select a game directory or exec a config and
    // then sit at the menu - "+exec" a settings file, say - and treating that
    // as "the user asked for a map" suppresses the attract loop for no good
    // reason. ("+game rerelease" was the obvious one; it is early now.)
#if USE_CLIENT
    // the arcade machine's Quake II (client/arcade.c): its demos, whatever a
    // client_start of the player's says
    if (CL_ArcadeChild()) {
        Com_StartAttractLoop(true);
    } else
#endif
    if (COM_DEDICATED ? !late_commands : CL_StartupActionPending()) {
        char *cmd = COM_DEDICATED ? "dedicated_start" : "client_start";

        if ((cmd = Cmd_AliasCommand(cmd)) != NULL) {
            Cbuf_AddText(&cmd_buffer, cmd);
            Cbuf_Execute(&cmd_buffer);
        }
#if USE_CLIENT
        else if (!COM_DEDICATED) {
            Com_StartAttractLoop(true);
        }
#endif
    }

    // even not given a starting map, dedicated server starts
    // listening for rcon commands (create socket after all configs
    // are executed to make sure port number is properly set)
    if (COM_DEDICATED || backdoor->integer) {
        NET_Config(NET_SERVER);
    }

    Com_AddConfigFile(COM_POSTINIT_CFG, FS_TYPE_REAL);
    Com_StartupMark("start-up action");
    Com_PrintStartupTimes();

    Com_Printf("====== " PRODUCT " initialized ======\n\n");

	if (fs_shareware->integer)
	{
		char* newgame = Cmd_AliasCommand("newgame");
		if (newgame != NULL && !strstr(newgame, "demo1"))
		{
			Com_WPrintf("\nWARNING: It looks like you have mixed game data files (.pak) from the shareware demo and the full game. The game might not function properly.\n\n");
		}
	}

    time(&com_startTime);

    com_eventTime = Sys_Milliseconds();
}

/*
=================
Qcommon_Frame
=================
*/
void Qcommon_Frame(void)
{
#if USE_CLIENT
    unsigned time_before, time_event, time_between, time_after;
    unsigned clientrem;
#endif
    unsigned oldtime, msec;
    static unsigned remaining;
    static float frac;

    if (setjmp(com_abortframe)) {
        return;            // an ERR_DROP was thrown
    }
    COM_NO_UNWIND(com_abortframe);

#if USE_CLIENT
    time_before = time_event = time_between = time_after = 0;

    if (host_speeds->integer)
        time_before = Sys_Milliseconds();
#endif

    // sleep on network sockets when running a dedicated server
    // still do a select(), but don't sleep when running a client!
    CPUPROF_BEGIN(NET_SLEEP);
    NET_Sleep(remaining);

    // calculate time spent running last frame and sleeping
    oldtime = com_eventTime;
    com_eventTime = Sys_Milliseconds();
    if (oldtime > com_eventTime) {
        oldtime = com_eventTime;
    }
    msec = com_eventTime - oldtime;

#if USE_CLIENT
    // spin until msec is non-zero if running a client
    if (!dedicated->integer && !com_timedemo->integer) {
        while (msec < 1) {
            bool break_now = CL_ProcessEvents();
            com_eventTime = Sys_Milliseconds();
            msec = com_eventTime - oldtime;
            if (break_now)
                break;
        }
    }
#endif

    // (the frame limiter's sleep: waiting, not the CPU's work - cpuprof.h)
    CPUPROF_END_WAIT(NET_SLEEP);

    if (msec > 250) {
        Com_DPrintf("Hitch warning: %u msec frame time\n", msec);
        msec = 100; // time was unreasonable,
        // host OS was hibernated or something
    }

    if (fixedtime->integer) {
        Cvar_ClampInteger(fixedtime, 1, 1000);
        msec = fixedtime->integer;
    } else if (timescale->value > 0) {
        float scale = timescale->value;
#if USE_CLIENT
        // The item wheel's bullet time, in single player.  It multiplies the
        // cvar rather than replacing it, so a timescale someone set by hand
        // still means what it said.
        scale *= CL_GetTimeScale();
#endif
        frac += msec * scale;
        msec = frac;
        frac -= msec;
    }

    // run local time
    com_localTime += msec;
    com_framenum++;

#if USE_CLIENT
    if (host_speeds->integer)
        time_event = Sys_Milliseconds();
#endif

    // run system console
    Sys_RunConsole();

    NET_UpdateStats();

    CPUPROF_BEGIN(SERVER);
    remaining = SV_Frame(msec);
    CPUPROF_END(SERVER);

    int waterLevel = SV_GetWaterLevel();
    
#if USE_CLIENT
    if (host_speeds->integer)
        time_between = Sys_Milliseconds();

    clientrem = CL_Frame(msec, waterLevel);

    if (remaining > clientrem) {
        remaining = clientrem;
    }

    if (host_speeds->integer)
        time_after = Sys_Milliseconds();

    if (host_speeds->integer) {
        int all, ev, sv, gm, cl, rf;

        all = time_after - time_before;
        ev = time_event - time_before;
        sv = time_between - time_event;
        cl = time_after - time_between;
        gm = time_after_game - time_before_game;
        rf = time_after_ref - time_before_ref;
        sv -= gm;
        cl -= rf;

        Com_Printf("all:%3i ev:%3i sv:%3i gm:%3i cl:%3i rf:%3i\n",
                   all, ev, sv, gm, cl, rf);
    }
#endif
}

