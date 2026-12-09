/*
Copyright (C) 2003-2006 Andrey Nazarov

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

#ifndef CLIENT_H
#define CLIENT_H

#include "common/cmd.h"
#include "common/net/net.h"
#include "common/utils.h"

#define CHAR_WIDTH  8
#define CHAR_HEIGHT 8

#if USE_CLIENT

#define MAX_LOCAL_SERVERS   16
#define MAX_STATUS_PLAYERS  64

typedef struct {
    char name[MAX_CLIENT_NAME];
    int ping;
    int score;
} playerStatus_t;

typedef struct {
    char infostring[MAX_INFO_STRING];
    playerStatus_t players[MAX_STATUS_PLAYERS];
    int numPlayers;
} serverStatus_t;

typedef struct {
    char map[MAX_QPATH];
    char pov[MAX_CLIENT_NAME];
    bool mvd;
} demoInfo_t;

typedef enum {
    ACT_MINIMIZED,
    ACT_RESTORED,
    ACT_ACTIVATED
} active_t;

bool CL_ProcessEvents(void);
#if USE_ICMP
void CL_ErrorEvent(netadr_t *from);
#endif
void CL_Init(void);
void CL_Disconnect(error_type_t type);
void CL_Shutdown(void);
unsigned CL_Frame(unsigned msec, int waterLevel);
void CL_RestartFilesystem(bool total);
void CL_Activate(active_t active);
void CL_UpdateUserinfo(cvar_t *var, from_t from);
void CL_SendStatusRequest(const netadr_t *address);
// A QUAKE III SERVER JOINED (client/q3live.c): its messages for the game,
// our moves and commands to it, our slot there; leaving it
struct q3live_cmd_s;
int CL_Q3Live_ReadMessage(int *seq, void *buffer, int size);
void CL_Q3Live_SendCmd(const struct q3live_cmd_s *cmd);
void CL_Q3Live_Command(const char *text);
int CL_Q3Live_ClientNum(void);
void CL_Q3Live_Disconnect(void);
bool CL_Q3Live_Active(void);
// a Quake III server's getstatus (QUAKE III SERVERS, main.c): its answer
// goes to UI_StatusEvent as a Quake II server's would
void CL_SendQ3StatusRequest(const netadr_t *address);
// a packet read off the client's socket by someone else, handled as usual
void CL_ForwardPacket(void);
demoInfo_t *CL_GetDemoInfo(const char *path, demoInfo_t *info);
bool CL_CheatsOK(void);

// True when nothing has actually started a game yet - no server running, not
// connected, no demo playing. Qcommon_Init asks this to decide whether to run
// the client_start action, rather than merely asking whether a + command was
// present on the command line: "+game rerelease" only picks a game directory.
bool CL_StartupActionPending(void);
// Perform a renderer restart that a CVAR_FILES/CVAR_REFRESH cvar left pending,
// instead of letting it land on whatever the next frame happens to be doing.
// Qcommon_Init calls this after the command line's + commands - "+game
// rerelease" re-execs the new gamedir's configs and can leave one pending -
// and before client_start, so a restart cannot interrupt the demo it starts.
void CL_ApplyPendingRestart(void);
// extra factor on the frame time, for the item wheel's bullet time
float CL_GetTimeScale(void);
void CL_SetSky(void);

#if USE_CURL
int HTTP_FetchFile(const char *url, void **data);
#endif

bool CL_ForwardToServer(void);
// adds the current command line as a clc_stringcmd to the client message.
// things like godmode, noclip, etc, are commands directed to the server,
// so when they are typed in at the console, they will need to be forwarded.

void Con_Init(void);
void Con_SetColor(color_index_t color);
void Con_Print(const char *text);
void Con_Printf(const char *fmt, ...) q_printf(1, 2);
void Con_Close(bool force);
void Con_SkipNotify(bool skip);

void SCR_BeginLoadingPlaque(void);
void SCR_EndLoadingPlaque(void);
void SCR_ModeChanged(void);
void SCR_UpdateScreen(void);

#define U32_BLACK   MakeColor(  0,   0,   0, 255)
#define U32_RED     MakeColor(255,   0,   0, 255)
#define U32_GREEN   MakeColor(  0, 255,   0, 255)
#define U32_YELLOW  MakeColor(255, 255,   0, 255)
#define U32_BLUE    MakeColor(  0,   0, 255, 255)
#define U32_CYAN    MakeColor(  0, 255, 255, 255)
#define U32_MAGENTA MakeColor(255,   0, 255, 255)
#define U32_WHITE   MakeColor(255, 255, 255, 255)

#define UI_LEFT             0x00000001
#define UI_RIGHT            0x00000002
#define UI_CENTER           (UI_LEFT | UI_RIGHT)
#define UI_BOTTOM           0x00000004
#define UI_TOP              0x00000008
#define UI_MIDDLE           (UI_BOTTOM | UI_TOP)
#define UI_DROPSHADOW       0x00000010
#define UI_ALTCOLOR         0x00000020
#define UI_IGNORECOLOR      0x00000040
#define UI_XORCOLOR         0x00000080
#define UI_AUTOWRAP         0x00000100
#define UI_MULTILINE        0x00000200
#define UI_DRAWCURSOR       0x00000400

extern const uint32_t   colorTable[8];

bool SCR_ParseColor(const char *s, color_t *color);

float V_CalcFov(float fov_x, float width, float height);

// Doom 3's own savegames as the slots of the save menu while it is played
// (client doom3.c, server save.c): a slot's label (Z_Malloc'd) or NULL, and a
// save or load handed to its engine - false = not done
char *CL_D3_SaveInfo(const char *game, const char *slot);
bool CL_D3_SaveGame(const char *game, const char *slot, bool load);

// THE ARCADE MACHINE'S CHILD (client/arcade.c): a Quake II this exe started
// for Doom 3's arcade machine ("+set arcade_child <name>"), drawing into the
// memory it shares with that host - no window. CL_ArcadeChild: 0 not one,
// else its game (1 Quake, 2 Quake II). The rest is its side of unix/video.c:
// its view's size (in place of a window), a finished frame, the host's
// events (each frame), and the mouse the host sent.
int CL_ArcadeChild(void);
bool CL_ArcadeChildVideo(void);
void CL_ArcadeChildPresent(const void *pixels, int pitch, int width, int height);
void CL_ArcadeChildEvents(void);
bool CL_ArcadeChildMotion(int *dx, int *dy);

#else // USE_CLIENT

#define CL_Init()                       (void)0
#define CL_Disconnect(type)             (void)0
#define CL_Shutdown()                   (void)0
#define CL_UpdateUserinfo(var, from)    (void)0
#define CL_ErrorEvent(from)             (void)0
#define CL_RestartFilesystem(total)     FS_Restart(total)
#define CL_ForwardToServer()            false
#define CL_CheatsOK()                   (bool)Cvar_VariableInteger("cheats")
#define CL_StartupActionPending()       false
#define CL_ApplyPendingRestart()        (void)0

#define Con_Init()                      (void)0
#define Con_SetColor(color)             (void)0
#define Con_Print(text)                 (void)0
#define Con_SkipNotify(skip)            (void)0

#define SCR_BeginLoadingPlaque()        (void)0
#define SCR_EndLoadingPlaque()          (void)0

#define CL_D3_SaveInfo(game, slot)      NULL
#define CL_D3_SaveGame(game, slot, load) false
#define CL_ArcadeChild()                0

#endif // !USE_CLIENT

#endif // CLIENT_H
