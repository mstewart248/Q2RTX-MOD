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
// cl_main.c  -- client main loop

#include "client.h"
#include "client/sound/vorbis.h"

cvar_t  *rcon_address;

cvar_t  *cl_noskins;
cvar_t  *cl_footsteps;
cvar_t  *cl_timeout;
cvar_t  *cl_predict;
cvar_t  *cl_demosmooth;
cvar_t  *cl_gunalpha;
cvar_t  *cl_q1_arc_rate;
cvar_t  *cl_muzzleflash_models;
cvar_t  *cl_muzzleflash_scale;
// Where YOUR player model holds its gun, for the mirror-only muzzle flash.
// Relative to the model as drawn - which is already slid 15 units back from
// the entity origin, see CL_MuzzleFlash. Tune by looking in a mirror.
cvar_t  *cl_muzzleflash_world_fwd;
cvar_t  *cl_muzzleflash_world_right;
cvar_t  *cl_muzzleflash_world_up;
cvar_t  *cl_muzzleflash_world_track;
cvar_t  *cl_muzzleflash_view_size;
cvar_t  *cl_muzzleflash_view_brightness;
cvar_t  *cl_muzzleflash_time;
cvar_t  *cl_muzzleflash_light;
cvar_t  *cl_muzzleflash_brightness;
cvar_t  *cl_muzzleflash_offset;
cvar_t  *cl_warn_on_fps_rounding;
cvar_t  *cl_maxfps;
static cvar_t *cl_cpustats;
static cvar_t *cl_cpustats_long;
static cvar_t *cl_cpustats_long_work;
cvar_t  *cl_async;
// Benchmark aid: keep full speed when the window is not active. Not archived, so a
// scripted run cannot leave it behind in q2config.cfg.
static cvar_t *cl_unfocused_fullspeed;
cvar_t  *r_maxfps;
cvar_t  *cl_autopause;

cvar_t  *cl_kickangles;
cvar_t  *cl_rollhack;
cvar_t  *cl_noglow;
cvar_t  *cl_nolerp;
cvar_t  *cl_demo_encoding;

#if USE_DEBUG
cvar_t  *cl_shownet;
cvar_t  *cl_showmiss;
cvar_t  *cl_showclamp;
#endif

cvar_t  *cl_player_model;
bool    cl_photo_third_person;  // see client.h
bool    cl_photo_no_gun;        // see client.h
cvar_t  *cl_thirdperson_angle;
cvar_t  *cl_thirdperson_range;

cvar_t  *cl_disable_particles;
cvar_t  *cl_disable_explosions;
cvar_t  *cl_dlight_hacks;
cvar_t  *cl_blaster_color;
cvar_t  *cl_ludicrous_gibs;
cvar_t  *cl_q1_gib_drops;
cvar_t  *cl_spheretrans_alpha;
cvar_t  *cl_tracker_bubble;
cvar_t  *cl_tracker_bubble_scale;
cvar_t  *cl_blood_spheres;
cvar_t  *cl_blood_sphere_radius;
cvar_t  *cl_quick_weapon_switch;
cvar_t  *cl_instant_weapon_switch;

cvar_t  *cl_chat_notify;
cvar_t  *cl_chat_sound;
cvar_t  *cl_chat_filter;
cvar_t  *cl_explosion_sprites;
cvar_t  *cl_explosion_frametime;

cvar_t  *cl_disconnectcmd;
cvar_t  *cl_changemapcmd;
cvar_t  *cl_beginmapcmd;

cvar_t  *cl_gibs;
cvar_t  *cl_flares;
cvar_t  *cl_flare_light_q1;
#if USE_FPS
cvar_t  *cl_updaterate;
#endif

cvar_t  *cl_protocol;

cvar_t  *gender_auto;

cvar_t  *cl_vwep;

cvar_t  *cl_cinematics;
cvar_t  *cl_hd_cinematics;
cvar_t  *cl_hd_cinematics_delay;
cvar_t  *cl_hd_cinematics_catchup;
cvar_t  *cl_hd_cinematics_mipmaps;
cvar_t  *cl_hd_cinematics_stats;

//
// userinfo
//
cvar_t  *info_password;
cvar_t  *info_spectator;
cvar_t  *info_name;
cvar_t  *info_skin;
cvar_t  *info_rate;
cvar_t  *info_fov;
cvar_t  *info_msg;
cvar_t  *info_hand;
cvar_t  *info_gender;
cvar_t  *info_uf;

#if USE_REF == REF_GL
extern cvar_t *gl_modulate_world;
extern cvar_t *gl_modulate_entities;
extern cvar_t *gl_brightness;
#endif

extern cvar_t *fs_shareware;

client_static_t cls;
client_state_t  cl;

centity_t   cl_entities[MAX_EDICTS];

// used for executing stringcmds
cmdbuf_t    cl_cmdbuf;
char        cl_cmdbuf_text[MAX_STRING_CHARS];

//======================================================================

typedef enum {
    REQ_FREE,
    REQ_STATUS_CL,
    REQ_STATUS_UI,
    REQ_INFO,
    REQ_RCON
} requestType_t;

typedef struct {
    requestType_t type;
    netadr_t adr;
    unsigned time;
} request_t;

// 512: two seconds of the browser's pings to Quake III's ~1500 servers at
// 250 a second (ui/servers.c CalcPingRate) - a far server's answer still
// finds its request
#define MAX_REQUESTS    512
#define REQUEST_MASK    (MAX_REQUESTS - 1)

static request_t    clientRequests[MAX_REQUESTS];
static unsigned     nextRequest;

static request_t *CL_AddRequest(const netadr_t *adr, requestType_t type)
{
    request_t *r;

    r = &clientRequests[nextRequest++ & REQUEST_MASK];
    r->adr = *adr;
    r->type = type;
    r->time = cls.realtime;

    return r;
}

static request_t *CL_FindRequest(void)
{
    request_t *r;
    int i, count;

    count = MAX_REQUESTS;
    if (count > nextRequest)
        count = nextRequest;

    // find the most recent request sent to this address
    for (i = 0; i < count; i++) {
        r = &clientRequests[(nextRequest - i - 1) & REQUEST_MASK];
        if (!r->type) {
            continue;
        }
        if (r->adr.type == NA_BROADCAST) {
            if (cls.realtime - r->time > 3000) {
                continue;
            }
            if (!NET_IsLanAddress(&net_from)) {
                continue;
            }
        } else {
            if (cls.realtime - r->time > 6000) {
                break;
            }
            if (!NET_IsEqualBaseAdr(&net_from, &r->adr)) {
                continue;
            }
        }

        return r;
    }

    return NULL;
}

//======================================================================

static void CL_UpdateGunSetting(void)
{
    int nogun;

    if (!cls.netchan) {
        return;
    }
    if (cls.serverProtocol < PROTOCOL_VERSION_R1Q2) {
        return;
    }

    if (cl_player_model->integer == CL_PLAYER_MODEL_DISABLED || info_hand->integer == 2) {
        nogun = 1;
    } else {
        nogun = 0;
    }

    MSG_WriteByte(clc_setting);
    MSG_WriteShort(CLS_NOGUN);
    MSG_WriteShort(nogun);
    MSG_FlushTo(&cls.netchan->message);
}

static void CL_UpdateGibSetting(void)
{
    if (!cls.netchan) {
        return;
    }
    if (cls.serverProtocol != PROTOCOL_VERSION_Q2PRO) {
        return;
    }

    MSG_WriteByte(clc_setting);
    MSG_WriteShort(CLS_NOGIBS);
    MSG_WriteShort(!cl_gibs->integer);
    MSG_FlushTo(&cls.netchan->message);
}

static void CL_UpdateFootstepsSetting(void)
{
    if (!cls.netchan) {
        return;
    }
    if (cls.serverProtocol != PROTOCOL_VERSION_Q2PRO) {
        return;
    }

    MSG_WriteByte(clc_setting);
    MSG_WriteShort(CLS_NOFOOTSTEPS);
    MSG_WriteShort(!cl_footsteps->integer);
    MSG_FlushTo(&cls.netchan->message);
}

static void CL_UpdatePredictSetting(void)
{
    if (!cls.netchan) {
        return;
    }
    if (cls.serverProtocol != PROTOCOL_VERSION_Q2PRO) {
        return;
    }

    MSG_WriteByte(clc_setting);
    MSG_WriteShort(CLS_NOPREDICT);
    MSG_WriteShort(!cl_predict->integer);
    MSG_FlushTo(&cls.netchan->message);
}

#if USE_FPS
static void CL_UpdateRateSetting(void)
{
    if (!cls.netchan) {
        return;
    }
    if (cls.serverProtocol != PROTOCOL_VERSION_Q2PRO) {
        return;
    }

    MSG_WriteByte(clc_setting);
    MSG_WriteShort(CLS_FPS);
    MSG_WriteShort(cl_updaterate->integer);
    MSG_FlushTo(&cls.netchan->message);
}
#endif

void CL_UpdateRecordingSetting(void)
{
    int rec;

    if (!cls.netchan) {
        return;
    }
    if (cls.serverProtocol < PROTOCOL_VERSION_R1Q2) {
        return;
    }

    if (cls.demo.recording) {
        rec = 1;
    } else {
        rec = 0;
    }

#if USE_CLIENT_GTV
    if (cls.gtv.state == ca_active) {
        rec |= 1;
    }
#endif

    MSG_WriteByte(clc_setting);
    MSG_WriteShort(CLS_RECORDING);
    MSG_WriteShort(rec);
    MSG_FlushTo(&cls.netchan->message);
}

/*
===================
CL_ClientCommand
===================
*/
void CL_ClientCommand(const char *string)
{
    if (!cls.netchan) {
        return;
    }

    Com_DDPrintf("%s: %s\n", __func__, string);

    MSG_WriteByte(clc_stringcmd);
    MSG_WriteString(string);
    MSG_FlushTo(&cls.netchan->message);
}

/*
===================
CL_ForwardToServer

adds the current command line as a clc_stringcmd to the client message.
things like godmode, noclip, etc, are commands directed to the server,
so when they are typed in at the console, they will need to be forwarded.
===================
*/
bool CL_ForwardToServer(void)
{
    char    *cmd;

    cmd = Cmd_Argv(0);
    if (cls.state != ca_active || *cmd == '-' || *cmd == '+') {
        return false;
    }

    // Doom 3's game: the player is its, so noclip, god, give, notarget and
    // kill go to its console. The Quake II game under it only holds the map
    // (Matt 2026-11-28: noclip said it was on but did nothing).
    if (CL_D3_Command(Cmd_RawArgsFrom(0)))
        return true;

    CL_ClientCommand(Cmd_RawArgsFrom(0));
    return true;
}

/*
==================
CL_ForwardToServer_f
==================
*/
static void CL_ForwardToServer_f(void)
{
    if (cls.state < ca_connected) {
        Com_Printf("Can't \"%s\", not connected\n", Cmd_Argv(0));
        return;
    }

    if (cls.demo.playback) {
        return;
    }

    // don't forward the first argument
    if (Cmd_Argc() > 1) {
        CL_ClientCommand(Cmd_RawArgs());
    }
}

/*
==================
CL_Pause_f
==================
*/
static void CL_Pause_f(void)
{
#if USE_MVD_CLIENT
    if (sv_running->integer == ss_broadcast) {
        Cbuf_InsertText(&cmd_buffer, "mvdpause @@\n");
        return;
    }
#endif

    // activate manual pause
    if (cl_paused->integer == 2) {
        Cvar_Set("cl_paused", "0");
    } else {
        Cvar_Set("cl_paused", "2");
    }

    CL_CheckForPause();
}

/*
=================
CL_PreferredProtocol

The protocol a new connection starts negotiating from. cl_protocol 0 (auto)
starts at Overdrive's own; the challenge reply then steps it down to the best
one the server offers, so a stock server still gets 36, 35 or 34. Setting it
to 34-36 skips Overdrive and plays as stock Quake II; setting it to
PROTOCOL_VERSION_OVERDRIVE refuses servers that are not Overdrive.
=================
*/
static int CL_PreferredProtocol(void)
{
    int protocol = cl_protocol->integer;

    if (protocol == PROTOCOL_VERSION_OVERDRIVE ||
        (protocol >= PROTOCOL_VERSION_DEFAULT && protocol <= PROTOCOL_VERSION_Q2PRO)) {
        return protocol;
    }

    return PROTOCOL_VERSION_OVERDRIVE;
}

/*
=================
CL_CheckForResend

Resend a connect message if the last one has timed out
=================
*/
void CL_CheckForResend(void)
{
    char tail[MAX_QPATH];
    char userinfo[MAX_INFO_STRING];
    int maxmsglen;

    if (cls.demo.playback) {
        return;
    }

    // if the local server is running and we aren't
    // then connect
    if (cls.state < ca_connecting && sv_running->integer > ss_loading) {
        strcpy(cls.servername, "localhost");
        cls.serverAddress.type = NA_LOOPBACK;
        // our own server, which speaks nothing else - whatever cl_protocol says
        cls.serverProtocol = PROTOCOL_VERSION_Q2PRO;
        cls.overdrive = true;

        // we don't need a challenge on the localhost
        cls.state = ca_connecting;
        cls.connect_time -= CONNECT_FAST;
        cls.connect_count = 0;

        cls.passive = false;

        Con_Popup(true);
        UI_OpenMenu(UIMENU_NONE);
    }

    // resend if we haven't gotten a reply yet
    if (cls.state != ca_connecting && cls.state != ca_challenging) {
        return;
    }

    if (cls.realtime - cls.connect_time < CONNECT_DELAY) {
        return;
    }

    cls.connect_time = cls.realtime;    // for retransmit requests
    cls.connect_count++;

    if (cls.state == ca_challenging) {
        Com_Printf("Requesting challenge... %i\n", cls.connect_count);
        OOB_PRINT(NS_CLIENT, &cls.serverAddress, "getchallenge\n");
        return;
    }

    //
    // We have gotten a challenge from the server, so try and connect.
    //
    Com_Printf("Requesting connection... %i\n", cls.connect_count);

    cls.userinfo_modified = 0;

    // use maximum allowed msglen for loopback
    maxmsglen = net_maxmsglen->integer;
    if (NET_IsLocalAddress(&cls.serverAddress)) {
        maxmsglen = MAX_PACKETLEN_WRITABLE;
    }

    // add protocol dependent stuff
    switch (cls.serverProtocol) {
    case PROTOCOL_VERSION_R1Q2:
        Q_snprintf(tail, sizeof(tail), " %d %d",
                   maxmsglen, PROTOCOL_VERSION_R1Q2_CURRENT);
        cls.quakePort = net_qport->integer & 0xff;
        break;
    case PROTOCOL_VERSION_Q2PRO:
        Q_snprintf(tail, sizeof(tail), " %d %d %d %d",
                   maxmsglen, net_chantype->integer, USE_ZLIB,
                   PROTOCOL_VERSION_Q2PRO_CURRENT);
        cls.quakePort = net_qport->integer & 0xff;
        break;
    default:
        tail[0] = 0;
        cls.quakePort = net_qport->integer;
        break;
    }

    // Overdrive's protocol is Q2PRO's with a number of its own, so it takes
    // the Q2PRO tail above
    Cvar_BitInfo(userinfo, CVAR_USERINFO);
    Netchan_OutOfBand(NS_CLIENT, &cls.serverAddress,
                      "connect %i %i %i \"%s\"%s\n",
                      cls.overdrive ? PROTOCOL_VERSION_OVERDRIVE : cls.serverProtocol,
                      cls.quakePort, cls.challenge, userinfo, tail);
}

static void CL_RecentIP_g(genctx_t *ctx)
{
    netadr_t *a;
    int i, j;

    j = cls.recent_head - RECENT_ADDR;
    if (j < 0) {
        j = 0;
    }
    for (i = cls.recent_head - 1; i >= j; i--) {
        a = &cls.recent_addr[i & RECENT_MASK];
        if (a->type) {
            Prompt_AddMatch(ctx, NET_AdrToString(a));
        }
    }
}

static void CL_Connect_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        CL_RecentIP_g(ctx);
        Com_Address_g(ctx);
    } else if (argnum == 2) {
        if (!ctx->partial[0] || (ctx->partial[0] == '3' && !ctx->partial[1])) {
            Prompt_AddMatch(ctx, "34");
            Prompt_AddMatch(ctx, "35");
            Prompt_AddMatch(ctx, "36");
            Prompt_AddMatch(ctx, STRINGIFY(PROTOCOL_VERSION_OVERDRIVE));
        }
    }
}

/*
================
CL_Connect_f

================
*/
static void CL_Connect_f(void)
{
    char    *server, *p;
    netadr_t    address;
    int protocol;
    int argc = Cmd_Argc();

	if (fs_shareware->integer)
	{
		Com_EPrintf("Multiplayer is not supported in the shareware version of the game.\n");
		return;
	}

    if (argc < 2) {
usage:
        Com_Printf("Usage: %s <server> [34|35|36|%d]\n", Cmd_Argv(0),
                   PROTOCOL_VERSION_OVERDRIVE);
        return;
    }

    if (argc > 2) {
        protocol = atoi(Cmd_Argv(2));
        if (protocol != PROTOCOL_VERSION_OVERDRIVE &&
            (protocol < PROTOCOL_VERSION_DEFAULT ||
             protocol > PROTOCOL_VERSION_Q2PRO)) {
            goto usage;
        }
    } else {
        protocol = CL_PreferredProtocol();
    }

    server = Cmd_Argv(1);

    // support quake2://<address>[/] scheme
    if (!Q_strncasecmp(server, "quake2://", 9)) {
        server += 9;
        if ((p = strchr(server, '/')) != NULL) {
            *p = 0;
        }
    }

    if (!NET_StringToAdr(server, &address, PORT_SERVER)) {
        Com_Printf("Bad server address\n");
        return;
    }

    // copy early to avoid potential cmd_argv[1] clobbering
    Q_strlcpy(cls.servername, server, sizeof(cls.servername));

    // if running a local server, kill it and reissue
    SV_Shutdown("Server was killed.\n", ERR_DISCONNECT);

    NET_Config(NET_CLIENT);

    CL_Disconnect(ERR_RECONNECT);

    cls.serverAddress = address;
    cls.serverProtocol = protocol;
    cls.protocolVersion = 0;
    cls.overdrive = false;  // settled by the challenge reply
    cls.passive = false;
    cls.state = ca_challenging;
    cls.connect_time -= CONNECT_FAST;
    cls.connect_count = 0;

    Con_Popup(true);

    CL_CheckForResend();

    Cvar_Set("timedemo", "0");
}

static void CL_FollowIP_f(void)
{
    netadr_t *a;
    int i, j;

    if (Cmd_Argc() > 1) {
        // optional second argument references less recent address
        j = atoi(Cmd_Argv(1)) + 1;
        clamp(j, 1, RECENT_ADDR);
    } else {
        j = 1;
    }

    i = cls.recent_head - j;
    if (i < 0) {
        Com_Printf("No IP address to follow.\n");
        return;
    }

    a = &cls.recent_addr[i & RECENT_MASK];
    if (a->type) {
        char *s = NET_AdrToString(a);
        Com_Printf("Following %s...\n", s);
        Cbuf_InsertText(cmd_current, va("connect %s\n", s));
    }
}

static void CL_PassiveConnect_f(void)
{
    netadr_t address;

    if (cls.passive) {
        cls.passive = false;
        Com_Printf("No longer listening for passive connections.\n");
        return;
    }

    // if running a local server, kill it and reissue
    SV_Shutdown("Server was killed.\n", ERR_DISCONNECT);

    NET_Config(NET_CLIENT);

    CL_Disconnect(ERR_RECONNECT);

    if (!NET_GetAddress(NS_CLIENT, &address)) {
        return;
    }

    cls.passive = true;
    Com_Printf("Listening for passive connections at %s.\n",
               NET_AdrToString(&address));
}

void CL_SendRcon(const netadr_t *adr, const char *pass, const char *cmd)
{
    NET_Config(NET_CLIENT);

    CL_AddRequest(adr, REQ_RCON);

    Netchan_OutOfBand(NS_CLIENT, adr, "rcon \"%s\" %s", pass, cmd);
}


/*
=====================
CL_Rcon_f

  Send the rest of the command line over as
  an unconnected command.
=====================
*/
static void CL_Rcon_f(void)
{
    netadr_t    address;

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <command>\n", Cmd_Argv(0));
        return;
    }

    if (!rcon_password->string[0]) {
        Com_Printf("You must set 'rcon_password' before "
                   "issuing an rcon command.\n");
        return;
    }

    if (!cls.netchan) {
        if (!rcon_address->string[0]) {
            Com_Printf("You must either be connected, "
                       "or set the 'rcon_address' cvar "
                       "to issue rcon commands.\n");
            return;
        }
        if (!NET_StringToAdr(rcon_address->string, &address, PORT_SERVER)) {
            Com_Printf("Bad address: %s\n", rcon_address->string);
            return;
        }
    } else {
        address = cls.netchan->remote_address;
    }

    CL_SendRcon(&address, rcon_password->string, COM_StripQuotes(Cmd_RawArgs()));
}

static void CL_Rcon_c(genctx_t *ctx, int argnum)
{
    Com_Generic_c(ctx, argnum - 1);
}

/*
=====================
CL_ClearState

=====================
*/
void CL_ClearState(void)
{
    // 16-bit coordinates until a serverdata says otherwise (CL_ParseServerData)
    msg_read_wide = false;

    S_StopAllSounds();
    CL_ClearEffects();
    CL_ClearTEnts();
    CL_ClearFootstepCache();
    LOC_FreeLocations();
    LE_FreeLights();
    CL_FreeDynamicLights();
    CL_FreeMapFog();
    SCR_ClearHudEvents();

    /* A cinematic has to die with the connection it was playing on. Nothing
       else stops one that is interrupted rather than finished: Esc during the
       attract loop's idlog.cin pauses it under the menu, and picking a new game
       from there disconnects and loads the map with cin.start_time still set.
       The moment the menu closed, SCR_RunCinematic resumed it inside the new
       level, found no frame, and took its "finished" path - which puts the
       loading plaque up over a live game (nothing takes it down again until
       the console is opened) and unregisters cl.image_precache[0], by then one
       of the map's own images. Vanilla Quake II stops it in CL_Disconnect.
       It must happen before the wipe below, while image_precache[0] is still
       the cinematic's frame, and only in ca_cinematic, where it is. */
    if (cls.state == ca_cinematic) {
        SCR_StopCinematic();
    }

    // wipe the entire cl structure
    BSP_Free(cl.bsp);
    memset(&cl, 0, sizeof(cl));
    memset(&cl_entities, 0, sizeof(cl_entities));

    // CL_FRAMETIME reads cl.frametime, so it must never be the zero the wipe
    // above just left behind. CL_ParseServerData overwrites this with whatever
    // rate the server or demo announces.
    CL_SetServerFrameTime(BASE_FRAMERATE);

    if (cls.state > ca_connected) {
        cls.state = ca_connected;
        CL_CheckForPause();
        CL_UpdateFrameTimes();
    }

    // unprotect game cvar
    fs_game->flags &= ~CVAR_ROM;

#if USE_REF == REF_GL
    // unprotect our custom modulate cvars
    if(gl_modulate_world) gl_modulate_world->flags &= ~CVAR_CHEAT;
    if(gl_modulate_entities) gl_modulate_entities->flags &= ~CVAR_CHEAT;
    if(gl_brightness) gl_brightness->flags &= ~CVAR_CHEAT;
#endif
}

/*
=====================
CL_Disconnect

Goes from a connected state to full screen console state
Sends a disconnect message to the server
This is also called on Com_Error, so it shouldn't cause any errors
=====================
*/
void CL_Disconnect(error_type_t type)
{
    // leaving the game leaves a Quake III server joined too - not the local
    // game restarting on its new map (ERR_RECONNECT, q3live.c)
    if (type != ERR_RECONNECT) {
        CL_Q3Live_Disconnect();
    }

    if (!cls.state) {
        return;
    }

    CL_D3_Disconnect(type == ERR_RECONNECT);    // Doom 3's game leaves its map too

    SCR_EndLoadingPlaque(); // get rid of loading plaque

    SCR_ClearChatHUD_f();   // clear chat HUD on server change

    if (cls.state > ca_disconnected && !cls.demo.playback) {
        EXEC_TRIGGER(cl_disconnectcmd);
    }

#if 0
    if (cls.ref_initialized) {
        R_CinematicSetPalette(NULL);
    }
#endif

    //cls.connect_time = 0;
    //cls.connect_count = 0;
    cls.passive = false;
#if USE_ICMP
    cls.errorReceived = false;
#endif

    if (cls.netchan) {
        // send a disconnect message to the server
        MSG_WriteByte(clc_stringcmd);
        MSG_WriteData("disconnect", 11);

        cls.netchan->Transmit(cls.netchan, msg_write.cursize, msg_write.data, 3);

        SZ_Clear(&msg_write);

        Netchan_Close(cls.netchan);
        cls.netchan = NULL;
    }

    // stop playback and/or recording
    CL_CleanupDemos();

    // stop download
    CL_CleanupDownloads();

    CL_ClearState();

    CL_GTV_Suspend();

    cls.state = ca_disconnected;
    cls.userinfo_modified = 0;

    if (type == ERR_DISCONNECT) {
        UI_OpenMenu(UIMENU_DEFAULT);
    } else {
        UI_OpenMenu(UIMENU_NONE);
    }

    CL_CheckForPause();

    CL_UpdateFrameTimes();
}

/*
================
CL_Disconnect_f
================
*/
static void CL_Disconnect_f(void)
{
    // still joining a Quake III server, with no game here yet (q3live.c)
    CL_Q3Live_Disconnect();

    if (cls.state > ca_disconnected) {
        Com_Error(ERR_DISCONNECT, "Disconnected from server");
    }
}

static void CL_ServerStatus_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        CL_RecentIP_g(ctx);
        Com_Address_g(ctx);
    }
}

/*
================
CL_ServerStatus_f
================
*/
static void CL_ServerStatus_f(void)
{
    char        *s;
    netadr_t    adr;
    neterr_t    ret;

    if (Cmd_Argc() < 2) {
        if (!cls.netchan) {
            Com_Printf("Usage: %s [address]\n", Cmd_Argv(0));
            return;
        }
        adr = cls.netchan->remote_address;
    } else {
        s = Cmd_Argv(1);
        if (!NET_StringToAdr(s, &adr, PORT_SERVER)) {
            Com_Printf("Bad address: %s\n", s);
            return;
        }
    }

    CL_AddRequest(&adr, REQ_STATUS_CL);

    NET_Config(NET_CLIENT);

    ret = OOB_PRINT(NS_CLIENT, &adr, "status");
    if (ret == NET_ERROR) {
        Com_Printf("%s to %s\n", NET_ErrorString(), NET_AdrToString(&adr));
    }
}

/*
====================
SortPlayers
====================
*/
static int SortPlayers(const void *v1, const void *v2)
{
    const playerStatus_t *p1 = (const playerStatus_t *)v1;
    const playerStatus_t *p2 = (const playerStatus_t *)v2;

    return p2->score - p1->score;
}

/*
====================
CL_ParseStatusResponse
====================
*/
static void CL_ParseStatusResponse(serverStatus_t *status, const char *string)
{
    playerStatus_t *player;
    const char *s;
    size_t infolen;

    // parse '\n' terminated infostring
    s = Q_strchrnul(string, '\n');

    // due to off-by-one error in the original version of Info_SetValueForKey,
    // some servers produce infostrings up to 512 characters long. work this
    // bug around by cutting off the last character(s).
    infolen = s - string;
    if (infolen >= MAX_INFO_STRING)
        infolen = MAX_INFO_STRING - 1;

    // copy infostring off
    memcpy(status->infostring, string, infolen);
    status->infostring[infolen] = 0;

    if (!Info_Validate(status->infostring))
        strcpy(status->infostring, "\\hostname\\badinfo");

    // parse optional player list
    status->numPlayers = 0;
    while (status->numPlayers < MAX_STATUS_PLAYERS) {
        player = &status->players[status->numPlayers];
        player->score = atoi(COM_Parse(&s));
        player->ping = atoi(COM_Parse(&s));
        Q_strlcpy(player->name, COM_Parse(&s), sizeof(player->name));
        if (!s)
            break;
        status->numPlayers++;
    }

    // sort players by frags
    qsort(status->players, status->numPlayers,
          sizeof(status->players[0]), SortPlayers);
}

static void CL_DumpStatusResponse(const serverStatus_t *status)
{
    int i;

    Com_Printf("Status response from %s\n\n", NET_AdrToString(&net_from));

    Info_Print(status->infostring);

    Com_Printf("\nNum Score Ping Name\n");
    for (i = 0; i < status->numPlayers; i++) {
        Com_Printf("%3i %5i %4i %s\n", i + 1,
                   status->players[i].score,
                   status->players[i].ping,
                   status->players[i].name);
    }
}

#if USE_UI
// a Quake III name or value without its colour codes ("^1Red" is "Red")
static void CL_StripQ3Colors(char *s)
{
    char *d = s;

    while (*s) {
        if (s[0] == '^' && s[1] && s[1] != '^' && Q_isalnum(s[1])) {
            s += 2;
            continue;
        }
        *d++ = *s++;
    }
    *d = 0;
}

// a key of a Quake III serverinfo, which can run to 1024 characters - past
// Info_ValueForKey's (MAX_INFO_STRING)
static void CL_Q3InfoValue(const char *info, const char *key, char *out, size_t size)
{
    const size_t keylen = strlen(key);
    const char *p = info;

    *out = 0;
    while (*p == '\\') {
        const char *k = p + 1, *v = strchr(k, '\\'), *e;

        if (!v)
            return;
        e = strchr(v + 1, '\\');
        if (!e)
            e = v + 1 + strlen(v + 1);
        if ((size_t)(v - k) == keylen && !Q_strncasecmp(k, key, keylen)) {
            size_t n = min((size_t)(e - (v + 1)), size - 1);

            memcpy(out, v + 1, n);
            out[n] = 0;
            return;
        }
        p = e;
    }
}

/*
====================
CL_ParseQ3StatusMessage

A Quake III server's "statusResponse" (QUAKE III SERVERS above): put into a
Quake II server's terms for the browser - its name (sv_hostname, without its
colours), game (gamename: baseq3, osp, cpma...), map, player limit
(sv_maxclients), whether it wants a password - then as many of its other
keys as fit, for the browser's rules list.
====================
*/
static void CL_ParseQ3StatusMessage(void)
{
    static const char *const keys[][2] = {
        { "hostname", "sv_hostname" }, { "game", "gamename" }, { "mapname", "mapname" },
        { "maxclients", "sv_maxclients" }, { "needpass", "g_needpass" }, { "gametype", "g_gametype" },
        { "version", "version" }, { "protocol", "protocol" }, { "fraglimit", "fraglimit" },
        { "timelimit", "timelimit" }, { "capturelimit", "capturelimit" },
        // whether it sends a map that isn't here (ui/servers.c q3_download)
        { "allowdownload", "sv_allowDownload" }, { "dlurl", "sv_dlURL" }
    };
    char string[MAX_NET_STRING], q3info[MAX_NET_STRING], value[MAX_INFO_STRING];
    char out[MAX_NET_STRING];
    serverStatus_t status;
    const char *players;
    request_t *r;
    size_t len;
    int i;

    MSG_ReadString(string, sizeof(string));

    r = CL_FindRequest();
    if (!r || r->type != REQ_STATUS_UI)
        return;

    // the serverinfo line, and the players' after it
    players = Q_strchrnul(string, '\n');
    len = min((size_t)(players - string), sizeof(q3info) - 1);
    memcpy(q3info, string, len);
    q3info[len] = 0;

    out[0] = 0;
    for (i = 0; i < (int)q_countof(keys); i++) {
        CL_Q3InfoValue(q3info, keys[i][1], value, sizeof(value));
        if (!value[0] && i == 1)
            Q_strlcpy(value, "baseq3", sizeof(value));
        if (!value[0])
            continue;
        CL_StripQ3Colors(value);
        if (strchr(value, '\\') || strchr(value, '"') || strchr(value, ';'))
            continue;
        if (strlen(out) + strlen(keys[i][0]) + strlen(value) + 2 >= MAX_INFO_STRING)
            break;
        Q_strlcat(out, va("\\%s\\%s", keys[i][0], value), sizeof(out));
    }
    Q_strlcat(out, *players ? players : "\n", sizeof(out));

    CL_ParseStatusResponse(&status, out);
    for (i = 0; i < status.numPlayers; i++)
        CL_StripQ3Colors(status.players[i].name);
    UI_StatusEvent(&status);

    r->type = REQ_FREE;
}
#endif

/*
====================
CL_ParsePrintMessage
====================
*/
static void CL_ParsePrintMessage(void)
{
    char string[MAX_NET_STRING];
    serverStatus_t status;
    request_t *r;

    MSG_ReadString(string, sizeof(string));

    r = CL_FindRequest();
    if (r) {
        switch (r->type) {
        case REQ_STATUS_CL:
            CL_ParseStatusResponse(&status, string);
            CL_DumpStatusResponse(&status);
            break;
#if USE_UI
        case REQ_STATUS_UI:
            CL_ParseStatusResponse(&status, string);
            UI_StatusEvent(&status);
            break;
#endif
        case REQ_RCON:
            Com_Printf("%s", string);
            return; // rcon may come in multiple packets

        default:
            return;
        }

        if (r->adr.type != NA_BROADCAST)
            r->type = REQ_FREE;
        return;
    }

    // finally, check is this is response from the server we are connecting to
    // and if so, start channenge cycle again
    if ((cls.state == ca_challenging || cls.state == ca_connecting) &&
        NET_IsEqualBaseAdr(&net_from, &cls.serverAddress)) {
        Com_Printf("%s", string);
        cls.state = ca_challenging;
        //cls.connect_count = 0;
        return;
    }

    Com_DPrintf("%s: dropped unrequested packet\n", __func__);
}

/*
=================
CL_ParseInfoMessage

Handle a reply from a ping
=================
*/
static void CL_ParseInfoMessage(void)
{
    char string[MAX_QPATH];
    request_t *r;

    r = CL_FindRequest();
    if (!r)
        return;
    if (r->type != REQ_INFO)
        return;

    MSG_ReadString(string, sizeof(string));
    Com_Printf("%s", string);
    if (r->adr.type != NA_BROADCAST)
        r->type = REQ_FREE;
}

/*
=================
CL_Changing_f

Just sent as a hint to the client that they should
drop to full console
=================
*/
static void CL_Changing_f(void)
{
    int i, j;
    char *s;

    if (cls.state < ca_connected) {
        return;
    }

    if (cls.demo.recording)
        CL_Stop_f();

    S_StopAllSounds();

    Com_Printf("Changing map...\n");

    if (!cls.demo.playback) {
        EXEC_TRIGGER(cl_changemapcmd);
        Cmd_ExecTrigger("#cl_changelevel");
    }

    /* A map change has to kill a running cinematic HERE, not just in
       CL_ClearState: that only stops one in ca_cinematic, and this line is
       what takes us out of it before CL_ClearState ever runs.  "map base1"
       typed into the console over idlog.cin got past it that way - the
       video sat paused under the console, resumed decoding the moment the
       new level was live, and when it ran out took its "finished" path,
       raising a loading plaque over the game that stayed up until the
       console was opened. */
    if (cls.state == ca_cinematic) {
        SCR_StopCinematic();
    }

    SCR_BeginLoadingPlaque();

    cls.state = ca_connected;   // not active anymore, but not disconnected
    cl.mapname[0] = 0;
    cl.configstrings[CS_NAME][0] = 0;

    CL_CheckForPause();

    CL_UpdateFrameTimes();

    // parse additional parameters
    j = Cmd_Argc();
    for (i = 1; i < j; i++) {
        s = Cmd_Argv(i);
        if (!strncmp(s, "map=", 4)) {
            Q_strlcpy(cl.mapname, s + 4, sizeof(cl.mapname));
        }
    }

    SCR_UpdateScreen();
}


/*
=================
CL_Reconnect_f

The server is changing levels
=================
*/
static void CL_Reconnect_f(void)
{
    if (cls.state >= ca_precached) {
        CL_Disconnect(ERR_RECONNECT);
    }

    if (cls.state >= ca_connected) {
        cls.state = ca_connected;

        if (cls.demo.playback) {
            return;
        }
        if (cls.download.file) {
            return; // if we are downloading, we don't change!
        }

        Com_Printf("Reconnecting...\n");

        CL_ClientCommand("new");
        return;
    }

    // issued manually at console
    if (cls.serverAddress.type == NA_UNSPECIFIED) {
        Com_Printf("No server to reconnect to.\n");
        return;
    }
    if (cls.serverAddress.type == NA_LOOPBACK) {
        Com_Printf("Can not reconnect to loopback.\n");
        return;
    }

    Com_Printf("Reconnecting...\n");

    cls.state = ca_challenging;
    cls.connect_time -= CONNECT_FAST;
    cls.connect_count = 0;

    SCR_UpdateScreen();
}

#ifdef USE_UI
/*
=================
CL_SendStatusRequest
=================
*/
void CL_SendStatusRequest(const netadr_t *address)
{
    NET_Config(NET_CLIENT);

    CL_AddRequest(address, REQ_STATUS_UI);

    OOB_PRINT(NS_CLIENT, address, "status");
}

/*
=================
CL_SendQ3StatusRequest

QUAKE III SERVERS (the server browser's, ui/servers.c q3master://): a Quake
III server asked for its status - "getstatus", answered "statusResponse",
its serverinfo on a line and a line per player ("score ping "name""), as a
Quake II server's "status" is answered (CL_ParseQ3StatusMessage).
=================
*/
void CL_SendQ3StatusRequest(const netadr_t *address)
{
    NET_Config(NET_CLIENT);

    CL_AddRequest(address, REQ_STATUS_UI);

    OOB_PRINT(NS_CLIENT, address, "getstatus");
}
#endif

/*
=================
CL_PingServers_f
=================
*/
static void CL_PingServers_f(void)
{
    netadr_t address;
    cvar_t *var;
    int i;

    NET_Config(NET_CLIENT);

    // send a broadcast packet
    memset(&address, 0, sizeof(address));
    address.type = NA_BROADCAST;
    address.port = BigShort(PORT_SERVER);

    Com_DPrintf("Pinging broadcast...\n");
    CL_AddRequest(&address, REQ_INFO);

    OOB_PRINT(NS_CLIENT, &address, "info 34");

    // send a packet to each address book entry
    for (i = 0; i < 64; i++) {
        var = Cvar_FindVar(va("adr%i", i));
        if (!var)
            break;

        if (!var->string[0])
            continue;

        if (!NET_StringToAdr(var->string, &address, PORT_SERVER)) {
            Com_Printf("Bad address: %s\n", var->string);
            continue;
        }

        Com_DPrintf("Pinging %s...\n", var->string);
        CL_AddRequest(&address, REQ_INFO);

        OOB_PRINT(NS_CLIENT, &address, "info 34");
    }
}

/*
=================
CL_Skins_f

Load or download any custom player skins and models
=================
*/
static void CL_Skins_f(void)
{
    int i;
    char *s;
    clientinfo_t *ci;

    if (cls.state < ca_loading) {
        Com_Printf("Must be in a level to load skins.\n");
        return;
    }

    CL_RegisterVWepModels();

    for (i = 0; i < MAX_CLIENTS; i++) {
        s = cl.configstrings[CS_PLAYERSKINS + i];
        if (!s[0])
            continue;
        ci = &cl.clientinfo[i];
        CL_LoadClientinfo(ci, s);
        if (!ci->model_name[0] || !ci->skin_name[0])
            ci = &cl.baseclientinfo;
        Com_Printf("client %d: %s --> %s/%s\n", i, s,
                   ci->model_name, ci->skin_name);
        SCR_UpdateScreen();
    }
}

static void cl_noskins_changed(cvar_t *self)
{
    int i;
    char *s;
    clientinfo_t *ci;

    if (cls.state < ca_loading) {
        return;
    }

    for (i = 0; i < MAX_CLIENTS; i++) {
        s = cl.configstrings[CS_PLAYERSKINS + i];
        if (!s[0])
            continue;
        ci = &cl.clientinfo[i];
        CL_LoadClientinfo(ci, s);
    }
}

static void cl_vwep_changed(cvar_t *self)
{
    if (cls.state < ca_loading) {
        return;
    }

    CL_RegisterVWepModels();
    cl_noskins_changed(self);
}

static void CL_Name_g(genctx_t *ctx)
{
    int i;
    char buffer[MAX_CLIENT_NAME];

    if (cls.state < ca_loading) {
        return;
    }

    for (i = 0; i < MAX_CLIENTS; i++) {
        Q_strlcpy(buffer, cl.clientinfo[i].name, sizeof(buffer));
        if (COM_strclr(buffer))
            Prompt_AddMatch(ctx, buffer);
    }
}


/*
=================
CL_ConnectionlessPacket

Responses to broadcasts, etc
=================
*/
static void CL_ConnectionlessPacket(void)
{
    char    string[MAX_STRING_CHARS];
    char    *s, *c;
    int     i, j, k;

    MSG_BeginReading();
    MSG_ReadLong(); // skip the -1

    if (MSG_ReadStringLine(string, sizeof(string)) >= sizeof(string)) {
        Com_DPrintf("Oversize message received.  Ignored.\n");
        return;
    }

    Cmd_TokenizeString(string, false);

    c = Cmd_Argv(0);

    Com_DPrintf("%s: %s\n", NET_AdrToString(&net_from), string);

    // challenge from the server we are connecting to
    if (!strcmp(c, "challenge")) {
        int mask = 0;

        if (cls.state < ca_challenging) {
            Com_DPrintf("Challenge received while not connecting.  Ignored.\n");
            return;
        }
        if (!NET_IsEqualBaseAdr(&net_from, &cls.serverAddress)) {
            Com_DPrintf("Challenge from different address.  Ignored.\n");
            return;
        }
        if (cls.state > ca_challenging) {
            Com_DPrintf("Dup challenge received.  Ignored.\n");
            return;
        }

        cls.challenge = atoi(Cmd_Argv(1));
        cls.state = ca_connecting;
        cls.connect_time -= CONNECT_INSTANT; // fire immediately
        //cls.connect_count = 0;

        // parse additional parameters
        j = Cmd_Argc();
        for (i = 2; i < j; i++) {
            s = Cmd_Argv(i);
            if (!strncmp(s, "p=", 2)) {
                s += 2;
                while (*s) {
                    k = strtoul(s, &s, 10);
                    if (k == PROTOCOL_VERSION_R1Q2) {
                        mask |= 1;
                    } else if (k == PROTOCOL_VERSION_Q2PRO) {
                        mask |= 2;
                    } else if (k == PROTOCOL_VERSION_OVERDRIVE) {
                        mask |= 4;
                    }
                    s = strchr(s, ',');
                    if (s == NULL) {
                        break;
                    }
                    s++;
                }
            }
        }

        // choose supported protocol. A second challenge - after a refusal such
        // as "server is full", or a reconnect - finds serverProtocol already
        // stepped down to Q2PRO for Overdrive, so ask for Overdrive again
        if (cls.overdrive) {
            cls.serverProtocol = PROTOCOL_VERSION_OVERDRIVE;
        }
        cls.overdrive = false;
        switch (cls.serverProtocol) {
        case PROTOCOL_VERSION_OVERDRIVE:
            if (mask & 4) {
                // Q2PRO's framing with our encoding on top
                cls.serverProtocol = PROTOCOL_VERSION_Q2PRO;
                cls.overdrive = true;
                break;
            }
            if (cl_protocol->integer == PROTOCOL_VERSION_OVERDRIVE) {
                Com_Error(ERR_DISCONNECT, "This is not a Quake II RTX Overdrive "
                          "server. Set the server protocol to auto or classic "
                          "Quake II (cl_protocol 0 or 36) to join it.");
            }
            // a stock server: play as stock Quake II, best protocol first
            cls.serverProtocol = PROTOCOL_VERSION_Q2PRO;
            // fall through
        case PROTOCOL_VERSION_Q2PRO:
            if (mask & 2) {
                break;
            }
            cls.serverProtocol = PROTOCOL_VERSION_R1Q2;
            // fall through
        case PROTOCOL_VERSION_R1Q2:
            if (mask & 1) {
                break;
            }
            // fall through
        default:
            cls.serverProtocol = PROTOCOL_VERSION_DEFAULT;
            break;
        }
        Com_DPrintf("Selected protocol %d\n", cls.serverProtocol);

        CL_CheckForResend();
        return;
    }

    // server connection
    if (!strcmp(c, "client_connect")) {
        netchan_type_t type;
        int anticheat = 0;
        char mapname[MAX_QPATH];
        bool got_server = false;

        if (cls.state < ca_connecting) {
            Com_DPrintf("Connect received while not connecting.  Ignored.\n");
            return;
        }
        if (!NET_IsEqualBaseAdr(&net_from, &cls.serverAddress)) {
            Com_DPrintf("Connect from different address.  Ignored.\n");
            return;
        }
        if (cls.state > ca_connecting) {
            Com_DPrintf("Dup connect received.  Ignored.\n");
            return;
        }

        if (cls.serverProtocol == PROTOCOL_VERSION_Q2PRO) {
            type = NETCHAN_NEW;
        } else {
            type = NETCHAN_OLD;
        }

        mapname[0] = 0;

        // parse additional parameters
        j = Cmd_Argc();
        for (i = 1; i < j; i++) {
            s = Cmd_Argv(i);
            if (!strncmp(s, "ac=", 3)) {
                s += 3;
                if (*s) {
                    anticheat = atoi(s);
                }
            } else if (!strncmp(s, "nc=", 3)) {
                s += 3;
                if (*s) {
                    type = atoi(s);
                    if (type != NETCHAN_OLD && type != NETCHAN_NEW) {
                        Com_Error(ERR_DISCONNECT,
                                  "Server returned invalid netchan type");
                    }
                }
            } else if (!strncmp(s, "map=", 4)) {
                Q_strlcpy(mapname, s + 4, sizeof(mapname));
            } else if (!strncmp(s, "dlserver=", 9)) {
                if (!got_server) {
                    HTTP_SetServer(s + 9);
                    got_server = true;
                }
            }
        }

        if (!got_server) {
            HTTP_SetServer(NULL);
        }

        Com_Printf("Connected to %s (protocol %d).\n",
                   NET_AdrToString(&cls.serverAddress),
                   cls.overdrive ? PROTOCOL_VERSION_OVERDRIVE : cls.serverProtocol);
        if (cls.netchan) {
            // this may happen after svc_reconnect
            Netchan_Close(cls.netchan);
        }
        cls.netchan = Netchan_Setup(NS_CLIENT, type, &cls.serverAddress,
                                    cls.quakePort, 1024, cls.serverProtocol);

#if USE_AC_CLIENT
        if (anticheat) {
            MSG_WriteByte(clc_nop);
            MSG_FlushTo(&cls.netchan->message);
            cls.netchan->Transmit(cls.netchan, 0, "", 3);
            S_StopAllSounds();
            cls.connect_count = -1;
            Com_Printf("Loading anticheat, this may take a few moments...\n");
            SCR_UpdateScreen();
            if (!Sys_GetAntiCheatAPI()) {
                Com_Printf("Trying to connect without anticheat.\n");
            } else {
                Com_LPrintf(PRINT_NOTICE, "Anticheat loaded successfully.\n");
            }
        }
#else
        if (anticheat >= 2) {
            Com_Printf("Anticheat required by server, "
                       "but no anticheat support linked in.\n");
        }
#endif

        CL_ClientCommand("new");
        cls.state = ca_connected;
        cls.connect_count = 0;
        strcpy(cl.mapname, mapname);   // for levelshot screen
        return;
    }

    if (!strcmp(c, "passive_connect")) {
        if (!cls.passive) {
            Com_DPrintf("Passive connect received while not connecting.  Ignored.\n");
            return;
        }
        s = NET_AdrToString(&net_from);
        Com_Printf("Received passive connect from %s.\n", s);

        cls.serverAddress = net_from;
        cls.serverProtocol = CL_PreferredProtocol();
        cls.overdrive = false;
        Q_strlcpy(cls.servername, s, sizeof(cls.servername));
        cls.passive = false;

        cls.state = ca_challenging;
        cls.connect_time -= CONNECT_FAST;
        cls.connect_count = 0;

        CL_CheckForResend();
        return;
    }

    // print command from somewhere
    if (!strcmp(c, "print")) {
        CL_ParsePrintMessage();
        return;
    }

#if USE_UI
    // a Quake III server answering the browser (CL_SendQ3StatusRequest)
    if (!strcmp(c, "statusResponse")) {
        CL_ParseQ3StatusMessage();
        return;
    }
#endif

    // server responding to a status broadcast
    if (!strcmp(c, "info")) {
        CL_ParseInfoMessage();
        return;
    }

    Com_DPrintf("Unknown connectionless packet command.\n");
}

/*
=================
CL_PacketEvent
=================
*/
static void CL_PacketEvent(void)
{
    if (msg_read.cursize < 4) {
        return;
    }

    // a Quake III server's, joined (q3live.c)
    if (CL_Q3Live_Packet()) {
        return;
    }

    //
    // remote command packet
    //
    if (*(int *)msg_read.data == -1) {
        CL_ConnectionlessPacket();
        return;
    }

    if (cls.state < ca_connected) {
        return;
    }

    if (!cls.netchan) {
        return;     // dump it if not connected
    }

    if (msg_read.cursize < 8) {
        Com_DPrintf("%s: runt packet\n", NET_AdrToString(&net_from));
        return;
    }

    //
    // packet from server
    //
    if (!NET_IsEqualAdr(&net_from, &cls.netchan->remote_address)) {
        Com_DPrintf("%s: sequenced packet without connection\n",
                    NET_AdrToString(&net_from));
        return;
    }

    if (!cls.netchan->Process(cls.netchan))
        return;     // wasn't accepted for some reason

#if USE_ICMP
    cls.errorReceived = false; // don't drop
#endif

    CL_ParseServerMessage();

    // if recording demo, write the message out
    if (cls.demo.recording && !cls.demo.paused && CL_FRAMESYNC) {
        CL_WriteDemoMessage(&cls.demo.buffer);
    }

    // if running GTV server, transmit to client
    CL_GTV_Transmit();

    if (!cls.netchan)
        return;     // might have disconnected

    SCR_LagSample();
}

// a packet the server browser read while it waited on Quake III's masters
// (ui/servers.c QueryQ3Masters) that was not theirs: handled as any
void CL_ForwardPacket(void)
{
    CL_PacketEvent();
}

#if USE_ICMP
void CL_ErrorEvent(netadr_t *from)
{
    UI_ErrorEvent(from);

    //
    // error packet from server
    //
    if (cls.state < ca_connected) {
        return;
    }
    if (!cls.netchan) {
        return;     // dump it if not connected
    }
    if (!NET_IsEqualBaseAdr(from, &cls.netchan->remote_address)) {
        return;
    }
    if (from->port && from->port != cls.netchan->remote_address.port) {
        return;
    }

    cls.errorReceived = true; // drop connection soon
}
#endif


//=============================================================================

/*
==============
CL_FixUpGender_f
==============
*/
static void CL_FixUpGender(void)
{
    char *p;
    char sk[MAX_QPATH];

    Q_strlcpy(sk, info_skin->string, sizeof(sk));
    if ((p = strchr(sk, '/')) != NULL)
        *p = 0;

    // a Quake III model says in its animation.cfg ("sex f")
    if (CL_Q3PlayersEnabled() && Q3P_ModelExists(sk)) {
        q3player_t *q3 = Q3P_Get(sk);

        if (q3) {
            char sex = Q3P_Sex(q3);

            Cvar_Set("gender", sex == 'f' ? "female" : sex == 'n' ? "none" : "male");
            info_gender->modified = false;
            return;
        }
    }

    if (Q_stricmp(sk, "male") == 0 || Q_stricmp(sk, "cyborg") == 0
        || Q_stricmp(sk, Q1P_MODEL_NAME) == 0)      // Quake's Ranger
        Cvar_Set("gender", "male");
    else if (Q_stricmp(sk, "female") == 0 || Q_stricmp(sk, "crackhor") == 0)
        Cvar_Set("gender", "female");
    else
        Cvar_Set("gender", "none");
    info_gender->modified = false;
}

void CL_UpdateUserinfo(cvar_t *var, from_t from)
{
    int i;

    if (var == info_skin && from > FROM_CONSOLE && gender_auto->integer) {
        CL_FixUpGender();
    }

    if (!cls.netchan) {
        return;
    }

    if (var->flags & CVAR_PRIVATE) {
        return;
    }

    if (cls.serverProtocol != PROTOCOL_VERSION_Q2PRO) {
        // transmit at next oportunity
        cls.userinfo_modified = MAX_PACKET_USERINFOS;
        goto done;
    }

    if (cls.userinfo_modified == MAX_PACKET_USERINFOS) {
        // can't hold any more
        goto done;
    }

    // check for the same variable being modified twice
    for (i = 0; i < cls.userinfo_modified; i++) {
        if (cls.userinfo_updates[i] == var) {
            Com_DDPrintf("%s: %u: %s [DUP]\n",
                         __func__, com_framenum, var->name);
            return;
        }
    }

    cls.userinfo_updates[cls.userinfo_modified++] = var;

done:
    Com_DDPrintf("%s: %u: %s [%d]\n",
                 __func__, com_framenum, var->name, cls.userinfo_modified);
}

/*
==============
CL_Userinfo_f
==============
*/
static void CL_Userinfo_f(void)
{
    char userinfo[MAX_INFO_STRING];

    Cvar_BitInfo(userinfo, CVAR_USERINFO);

    Com_Printf("User info settings:\n");
    Info_Print(userinfo);
}

/*
=================
CL_RestartSound_f

Restart the sound subsystem so it can pick up
new parameters and flush all sounds
=================
*/
static void CL_RestartSound_f(void)
{
    S_Shutdown();
    S_Init();
    CL_RegisterSounds();
}

/*
=================
CL_PlaySound_f

Moved here from sound code so that command is always registered.
=================
*/
static void CL_PlaySound_c(genctx_t *ctx, int state)
{
    FS_File_g("sound", "*.wav", FS_SEARCH_SAVEPATH | FS_SEARCH_BYFILTER | FS_SEARCH_STRIPEXT, ctx);
}

static void CL_PlaySound_f(void)
{
    int     i;
    char name[MAX_QPATH];

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <sound> [...]\n", Cmd_Argv(0));
        return;
    }

    for (i = 1; i < Cmd_Argc(); i++) {
        Cmd_ArgvBuffer(i, name, sizeof(name));
        COM_DefaultExtension(name, ".wav", sizeof(name));
        S_StartLocalSound(name);
    }
}

static int precache_spawncount;

/*
=================
CL_Begin

Called after all downloads are done. Not used for demos.
=================
*/
void CL_Begin(void)
{
#if USE_REF == REF_GL
    if (!Q_stricmp(cl.gamedir, "gloom")) {
        // cheat protect our custom modulate cvars
        gl_modulate_world->flags |= CVAR_CHEAT;
        gl_modulate_entities->flags |= CVAR_CHEAT;
        gl_brightness->flags |= CVAR_CHEAT;
    }
#endif

    Cvar_FixCheats();

    CL_PrepRefresh();
    CL_LoadState(LOAD_SOUNDS);
    CL_RegisterSounds();
    Com_LoadMark("sounds");
    LOC_LoadLocations();
    // the candidates have to exist before the light editor reads its file:
    // an adopted map light is stored by origin and resolved against them.
    CL_LoadDynamicLights();
    LE_LoadLights();
    CL_LoadMapFog();
    Com_LoadMark("lights and fog");
    CL_LoadState(LOAD_NONE);
    cls.state = ca_precached;

#if USE_FPS
    CL_UpdateRateSetting();
#endif

    CL_ClientCommand(va("begin %i\n", precache_spawncount));

    CL_UpdateGunSetting();
    CL_UpdateBlendSetting();
    CL_UpdateGibSetting();
    CL_UpdateFootstepsSetting();
    CL_UpdatePredictSetting();
    CL_UpdateRecordingSetting();
}

/*
=================
CL_Precache_f

The server will send this command right
before allowing the client into the server
=================
*/
static void CL_Precache_f(void)
{
    if (cls.state < ca_connected) {
        return;
    }

    cls.state = ca_loading;
    // a demo or a remote server: the map load's timing line starts here, not
    // at a local server's map command (Com_LoadBegin in SV_ParseMapCmd)
    if (!Com_LoadActive())
        Com_LoadBegin();
    Com_LoadMark("connect");
    CL_LoadState(LOAD_MAP);

    S_StopAllSounds();

    CL_RegisterVWepModels();

    // demos use different precache sequence
    if (cls.demo.playback) {
        CL_RegisterBspModels();
        CL_PrepRefresh();
        CL_LoadState(LOAD_SOUNDS);
        CL_RegisterSounds();

        /* Everything below is read out of the MAP and the map's own config, not
           out of the connection, so a demo needs it exactly as much as a live
           game does - CL_Begin does all four and says in its header that it is
           "not used for demos", which is how they came to be missing here.
           Without CL_LoadMapFog the worldspawn fog keys are never parsed,
           cl_mapfog.valid stays false, and CL_GetMapFog refuses every frame:
           levels that are meant to be full of fog play back perfectly clear.
           The light loaders were missing for the same reason, and the dynamic
           lights have to exist before the light editor resolves its own by
           origin against them. */
        LOC_LoadLocations();
        CL_LoadDynamicLights();
        LE_LoadLights();
        CL_LoadMapFog();

        CL_LoadState(LOAD_NONE);
        cls.state = ca_precached;
        return;
    }

    precache_spawncount = atoi(Cmd_Argv(1));

    CL_ResetPrecacheCheck();
    CL_RequestNextDownload();

    if (cls.state != ca_precached) {
        cls.state = ca_connected;
    }
}

typedef struct {
    list_t entry;
    unsigned hits;
    char match[1];
} ignore_t;

static list_t   cl_ignore_text;
static list_t   cl_ignore_nick;

static ignore_t *find_ignore(list_t *list, const char *match)
{
    ignore_t *ignore;

    LIST_FOR_EACH(ignore_t, ignore, list, entry) {
        if (!strcmp(ignore->match, match)) {
            return ignore;
        }
    }

    return NULL;
}

static void list_ignores(list_t *list)
{
    ignore_t *ignore;

    if (LIST_EMPTY(list)) {
        Com_Printf("No ignore filters.\n");
        return;
    }

    Com_Printf("Current ignore filters:\n");
    LIST_FOR_EACH(ignore_t, ignore, list, entry) {
        Com_Printf("\"%s\" (%u hit%s)\n", ignore->match,
                   ignore->hits, ignore->hits == 1 ? "" : "s");
    }
}

static void add_ignore(list_t *list, const char *match, size_t minlen)
{
    ignore_t *ignore;
    size_t matchlen;

    // don't create the same ignore twice
    if (find_ignore(list, match)) {
        return;
    }

    matchlen = strlen(match);
    if (matchlen < minlen) {
        Com_Printf("Match string \"%s\" is too short.\n", match);
        return;
    }

    ignore = Z_Malloc(sizeof(*ignore) + matchlen);
    ignore->hits = 0;
    memcpy(ignore->match, match, matchlen + 1);
    List_Append(list, &ignore->entry);
}

static void remove_ignore(list_t *list, const char *match)
{
    ignore_t *ignore;

    ignore = find_ignore(list, match);
    if (!ignore) {
        Com_Printf("Can't find ignore filter \"%s\"\n", match);
        return;
    }

    List_Remove(&ignore->entry);
    Z_Free(ignore);
}

static void remove_all_ignores(list_t *list)
{
    ignore_t *ignore, *next;
    int count = 0;

    LIST_FOR_EACH_SAFE(ignore_t, ignore, next, list, entry) {
        Z_Free(ignore);
        count++;
    }

    Com_Printf("Removed %d ignore filter%s.\n", count, count == 1 ? "" : "s");
    List_Init(list);
}

static void CL_IgnoreText_f(void)
{
    if (Cmd_Argc() == 1) {
        list_ignores(&cl_ignore_text);
        return;
    }

    add_ignore(&cl_ignore_text, Cmd_ArgsFrom(1), 3);
}

static void CL_UnIgnoreText_f(void)
{
    if (Cmd_Argc() == 1) {
        list_ignores(&cl_ignore_text);
        return;
    }

    if (Cmd_Argc() == 2 && !strcmp(Cmd_Argv(1), "all")) {
        remove_all_ignores(&cl_ignore_text);
        return;
    }

    remove_ignore(&cl_ignore_text, Cmd_ArgsFrom(1));
}

static void CL_IgnoreNick_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        CL_Name_g(ctx);
    }
}

static void CL_UnIgnoreNick_c(genctx_t *ctx, int argnum)
{
    ignore_t *ignore;

    if (argnum == 1) {
        LIST_FOR_EACH(ignore_t, ignore, &cl_ignore_nick, entry) {
            Prompt_AddMatch(ctx, ignore->match);
        }
    }
}

static void CL_IgnoreNick_f(void)
{
    if (Cmd_Argc() == 1) {
        list_ignores(&cl_ignore_nick);
        return;
    }

    add_ignore(&cl_ignore_nick, Cmd_Argv(1), 1);
}

static void CL_UnIgnoreNick_f(void)
{
    if (Cmd_Argc() == 1) {
        list_ignores(&cl_ignore_nick);
        return;
    }

    if (Cmd_Argc() == 2 && !strcmp(Cmd_Argv(1), "all")) {
        remove_all_ignores(&cl_ignore_nick);
        return;
    }

    remove_ignore(&cl_ignore_nick, Cmd_Argv(1));
}

static bool match_ignore_nick_2(const char *nick, const char *s)
{
    size_t len = strlen(nick);

    if (!strncmp(s, nick, len) && !strncmp(s + len, ": ", 2))
        return true;

    if (*s == '(') {
        s++;
        return !strncmp(s, nick, len) && !strncmp(s + len, "): ", 3);
    }

    return false;
}

static bool match_ignore_nick(const char *nick, const char *s)
{
    if (match_ignore_nick_2(nick, s))
        return true;

    if (*s == '[') {
        char *p = strstr(s + 1, "] ");
        if (p)
            return match_ignore_nick_2(nick, p + 2);
    }

    return false;
}

/*
=================
CL_CheckForIgnore
=================
*/
bool CL_CheckForIgnore(const char *s)
{
    char buffer[MAX_STRING_CHARS];
    ignore_t *ignore;

    if (LIST_EMPTY(&cl_ignore_text) && LIST_EMPTY(&cl_ignore_nick)) {
        return false;
    }

    Q_strlcpy(buffer, s, sizeof(buffer));
    COM_strclr(buffer);

    LIST_FOR_EACH(ignore_t, ignore, &cl_ignore_text, entry) {
        if (Com_WildCmp(ignore->match, buffer)) {
            ignore->hits++;
            return true;
        }
    }

    LIST_FOR_EACH(ignore_t, ignore, &cl_ignore_nick, entry) {
        if (match_ignore_nick(ignore->match, buffer)) {
            ignore->hits++;
            return true;
        }
    }

    return false;
}

/*
=================
CL_WhatIsIt_f

whatisit [substring] - names what you are looking at, out of the CLIENT's copy
of the entity: the model it was actually given (by name, from the configstring
table), its skin index, frame, effects and renderfx.

WHY THIS IS A CLIENT COMMAND. The game library has a "whatisit" of its own that
knows the classname and the spawn fields, and it is the better answer when a
game is running - so this one forwards to it as well. But a demo has no game
library and no server, so during playback that one answers nothing at all, and
a demo is exactly where a wrong-looking monster tends to be caught.

What the client has is the pair that decides what you SEE: modelindex and
skinnum. Two models that are reskins of each other are indistinguishable in a
screenshot and obvious here - models/monsters/soldier and .../soldierh have the
same 434 triangles and the same six skin slots, so "which of the two is this"
cannot be answered by looking at it, only by reading the name back.

It aims with cl.refdef rather than the player's view angles, and the free
camera writes its position and angles into cl.refdef before the frame is drawn
(vkpt/freecam.c), so this follows the free camera: pause the demo, fly up to
the thing and ask.

With a substring it skips aiming and lists every entity in the frame whose
model name contains it, which is the practical way to catch something that is
only on screen for a moment.
=================
*/
static void CL_WhatIsIt_f(void)
{
    const char *filter = Cmd_Argc() > 1 ? Cmd_Argv(1) : NULL;
    const entity_state_t *best = NULL;
    float bestdot = 0.94f, bestdist = 0;
    vec3_t forward;
    int count = 0;

    if (cls.state != ca_active) {
        Com_Printf("Must be in a level.\n");
        return;
    }

    AngleVectors(cl.refdef.viewangles, forward, NULL, NULL);

    for (int i = 0; i < cl.frame.numEntities; i++) {
        const entity_state_t *s =
            &cl.entityStates[(cl.frame.firstEntity + i) & PARSE_ENTITIES_MASK];
        const char *model = s->modelindex && s->modelindex < MAX_MODELS
            ? cl.configstrings[CS_MODEL(s->modelindex)] : "";
        vec3_t dir;
        float dist, dot;

        VectorSubtract(s->origin, cl.refdef.vieworg, dir);
        dist = VectorNormalize(dir);
        dot = DotProduct(dir, forward);

        // A monster's origin is between its feet, so aiming at the body misses
        // it by a few degrees at close range. Score the chest as well.
        dir[2] += 24.0f / max(dist, 1.0f);
        VectorNormalize(dir);
        dot = max(dot, DotProduct(dir, forward));

        if (filter) {
            if (!*model || !Q_stristr(model, filter))
                continue;
            Com_Printf("#%d %s skin %d frame %d fx %#x rfx %#x  %.0f units%s\n",
                       s->number, model, s->skinnum, s->frame, s->effects,
                       s->renderfx, dist, dot > 0 ? "" : " (behind you)");
            count++;
            continue;
        }

        if (dot > bestdot) {
            bestdot = dot;
            bestdist = dist;
            best = s;
        }
    }

    if (filter) {
        Com_Printf("%d entit%s matching \"%s\"\n", count, count == 1 ? "y" : "ies", filter);
    } else if (best) {
        Com_Printf("#%d %s skin %d frame %d fx %#x rfx %#x  %.0f units\n",
                   best->number,
                   best->modelindex && best->modelindex < MAX_MODELS
                   ? cl.configstrings[CS_MODEL(best->modelindex)]
                                    : "(no model)",
                   best->skinnum, best->frame, best->effects, best->renderfx, bestdist);
    } else {
        Com_Printf("Nothing under the crosshair. "
                   "Try \"whatisit <part of a model name>\" to list what is in the frame.\n");
    }

    // The game library's version knows the classname, the style and the health,
    // which is the other half of the answer whenever there is a game to ask.
    if (!cls.demo.playback)
        CL_ForwardToServer();
}

static void CL_DumpClients_f(void)
{
    int i;

    if (cls.state != ca_active) {
        Com_Printf("Must be in a level to dump.\n");
        return;
    }

    for (i = 0; i < MAX_CLIENTS; i++) {
        if (!cl.clientinfo[i].name[0]) {
            continue;
        }

        Com_Printf("%3i: %s\n", i, cl.clientinfo[i].name);
    }
}

static void dump_program(const char *text, const char *name)
{
    char buffer[MAX_OSPATH];

    if (cls.state != ca_active) {
        Com_Printf("Must be in a level to dump.\n");
        return;
    }

    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s <filename>\n", Cmd_Argv(0));
        return;
    }

    if (!*text) {
        Com_Printf("No %s to dump.\n", name);
        return;
    }

    if (FS_EasyWriteFile(buffer, sizeof(buffer), FS_MODE_WRITE | FS_FLAG_TEXT,
                         "layouts/", Cmd_Argv(1), ".txt", text, strlen(text))) {
        Com_Printf("Dumped %s program to %s.\n", name, buffer);
    }
}

static void CL_DumpStatusbar_f(void)
{
    dump_program(cl.configstrings[CS_STATUSBAR], "status bar");
}

static void CL_DumpLayout_f(void)
{
    dump_program(cl.layout, "layout");
}

static const cmd_option_t o_writeconfig[] = {
    { "a", "aliases", "write aliases" },
    { "b", "bindings", "write bindings" },
    { "c", "cvars", "write archived cvars" },
    { "h", "help", "display this help message" },
    { "m", "modified", "write modified cvars" },
    { NULL }
};

static void CL_WriteConfig_c(genctx_t *ctx, int argnum)
{
    Cmd_Option_c(o_writeconfig, Cmd_Config_g, ctx, argnum);
}

/*
===============
CL_WriteConfig_f
===============
*/
static void CL_WriteConfig_f(void)
{
    char buffer[MAX_OSPATH];
    bool aliases = false, bindings = false, modified = false;
    int c, mask = 0;
    qhandle_t f;

    while ((c = Cmd_ParseOptions(o_writeconfig)) != -1) {
        switch (c) {
        case 'a':
            aliases = true;
            break;
        case 'b':
            bindings = true;
            break;
        case 'c':
            mask |= CVAR_ARCHIVE;
            break;
        case 'h':
            Cmd_PrintUsage(o_writeconfig, "<filename>");
            Com_Printf("Save current configuration into file.\n");
            Cmd_PrintHelp(o_writeconfig);
            return;
        case 'm':
            modified = true;
            mask = ~0;
            break;
        default:
            return;
        }
    }

    if (!cmd_optarg[0]) {
        Com_Printf("Missing filename argument.\n");
        Cmd_PrintHint();
        return;
    }

    if (!aliases && !bindings && !mask) {
        bindings = true;
        mask = CVAR_ARCHIVE;
    }

    f = FS_EasyOpenFile(buffer, sizeof(buffer), FS_MODE_WRITE | FS_FLAG_TEXT,
                        "configs/", cmd_optarg, ".cfg");
    if (!f) {
        return;
    }

    FS_FPrintf(f, "// generated by q2pro\n");

    if (bindings) {
        FS_FPrintf(f, "\n// key bindings\n");
        Key_WriteBindings(f);
    }
    if (aliases) {
        FS_FPrintf(f, "\n// command aliases\n");
        Cmd_WriteAliases(f);
    }
    if (mask) {
        FS_FPrintf(f, "\n//%s cvars\n", modified ? "modified" : "archived");
        Cvar_WriteVariables(f, mask, modified);
    }

    if (FS_CloseFile(f))
        Com_EPrintf("Error writing %s\n", buffer);
    else
        Com_Printf("Wrote %s.\n", buffer);
}

static void CL_Say_c(genctx_t *ctx, int argnum)
{
    CL_Name_g(ctx);
}

static size_t CL_Mapname_m(char *buffer, size_t size)
{
    return Q_strlcpy(buffer, cl.mapname, size);
}

static size_t CL_Server_m(char *buffer, size_t size)
{
    return Q_strlcpy(buffer, cls.servername, size);
}

static size_t CL_Ups_m(char *buffer, size_t size)
{
    vec3_t vel;

    if (cl.frame.clientNum == CLIENTNUM_NONE) {
        if (size) {
            *buffer = 0;
        }
        return 0;
    }

    if (!cls.demo.playback && cl.frame.clientNum == cl.clientNum &&
        cl_predict->integer) {
        VectorCopy(cl.predicted_velocity, vel);
    } else {
        VectorScale(cl.frame.ps.pmove.velocity, 0.125f, vel);
    }

    return Q_scnprintf(buffer, size, "%.f", VectorLength(vel));
}

static size_t CL_Timer_m(char *buffer, size_t size)
{
    int hour, min, sec;

    sec = cl.time / 1000;
    min = sec / 60; sec %= 60;
    hour = min / 60; min %= 60;

    if (hour) {
        return Q_scnprintf(buffer, size, "%i:%i:%02i", hour, min, sec);
    }
    return Q_scnprintf(buffer, size, "%i:%02i", min, sec);
}

static size_t CL_DemoPos_m(char *buffer, size_t size)
{
    int sec, min, framenum;

    if (cls.demo.playback)
        framenum = cls.demo.frames_read;
    else
#if USE_MVD_CLIENT
        if (MVD_GetDemoPercent(NULL, &framenum) == -1)
#endif
            framenum = 0;

    sec = framenum / 10; framenum %= 10;
    min = sec / 60; sec %= 60;

    return Q_scnprintf(buffer, size,
                       "%d:%02d.%d", min, sec, framenum);
}

static size_t CL_Fps_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%i", C_FPS);
}

static size_t R_Fps_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%i", R_FPS);
}

static size_t CL_Mps_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%i", C_MPS);
}

static size_t CL_Pps_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%i", C_PPS);
}

static size_t CL_Ping_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%i", cls.measure.ping);
}

static size_t CL_Lag_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%.2f%%", cls.netchan ?
                       ((float)cls.netchan->total_dropped /
                        cls.netchan->total_received) * 100.0f : 0);
}

static size_t CL_Health_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%i", cl.frame.ps.stats[STAT_HEALTH]);
}

static size_t CL_Ammo_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%i", cl.frame.ps.stats[STAT_AMMO]);
}

static size_t CL_Armor_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%i", cl.frame.ps.stats[STAT_ARMOR]);
}

static size_t CL_WeaponModel_m(char *buffer, size_t size)
{
    return Q_scnprintf(buffer, size, "%s",
                       cl.frame.ps.gunindex < MAX_MODELS
                       ? cl.configstrings[CS_MODEL(cl.frame.ps.gunindex)] : "");
}

static size_t CL_Cluster_m(char *buffer, size_t size)
{
	return Q_scnprintf(buffer, size, "%i", cl.refdef.feedback.viewcluster);
}

static size_t CL_ClusterThere_m(char *buffer, size_t size)
{
	return Q_scnprintf(buffer, size, "%i", cl.refdef.feedback.lookatcluster);
}

static size_t CL_NumLightPolys_m(char *buffer, size_t size)
{
	return Q_scnprintf(buffer, size, "%i", cl.refdef.feedback.num_light_polys);
}

static size_t CL_Material_m(char *buffer, size_t size)
{
	return Q_scnprintf(buffer, size, "%s", cl.refdef.feedback.view_material);
}

static size_t CL_Material_Override_m(char *buffer, size_t size)
{
	return Q_scnprintf(buffer, size, "%s", cl.refdef.feedback.view_material_override);
}

static size_t CL_ViewPos_m(char *buffer, size_t size)
{
	return Q_scnprintf(buffer, size, "(%.1f, %.1f, %.1f)", cl.refdef.vieworg[0], cl.refdef.vieworg[1], cl.refdef.vieworg[2]);
}

static size_t CL_ViewDir_m(char *buffer, size_t size)
{
	return Q_scnprintf(buffer, size, "(%.3f, %.3f, %.3f)", cl.v_forward[0], cl.v_forward[1], cl.v_forward[2]);
}

static size_t CL_HdrColor_m(char *buffer, size_t size)
{
	const float* color = cl.refdef.feedback.hdr_color;
	return Q_scnprintf(buffer, size, "(%.5f, %.5f, %.5f)", color[0], color[1], color[2]);
}

static size_t CL_ResolutionScale_m(char *buffer, size_t size)
{
	return Q_scnprintf(buffer, size, "%d", cl.refdef.feedback.resolution_scale);
}

int CL_GetFps(void)
{
	return C_FPS;
}

int CL_GetResolutionScale(void)
{
	return cl.refdef.feedback.resolution_scale;
}

// Presents per rendered frame: 1 normally, or the DLSS-G multiplier when frame
// generation is running. A renderer that never sets it reads 0, hence the fallback.
int CL_GetPresentedFramesPerRender(void)
{
	int per = cl.refdef.feedback.presented_frames;
	return per > 0 ? per : 1;
}

/*
===============
CL_WriteConfig

Writes key bindings and archived cvars to config.cfg
===============
*/
void CL_WriteConfig(void)
{
    qhandle_t f;
    int ret;

    // the arcade machine's Quake II (arcade.c) runs on the player's config
    // with its own + commands over it: never written back
    if (CL_ArcadeChild())
        return;

    ret = FS_OpenFile(COM_CONFIG_CFG, &f, FS_MODE_WRITE | FS_FLAG_TEXT);
    if (!f) {
        Com_EPrintf("Couldn't open %s for writing: %s\n",
                    COM_CONFIG_CFG, Q_ErrorString(ret));
        return;
    }

    FS_FPrintf(f, "// generated by " APPLICATION ", do not modify\n");

    Key_WriteBindings(f);
    Cvar_WriteVariables(f, CVAR_ARCHIVE, false);

    if (FS_CloseFile(f))
        Com_EPrintf("Error writing %s\n", COM_CONFIG_CFG);
}

/*
====================
CL_RestartFilesystem

Flush caches and restart the VFS.
====================
*/
void CL_RestartFilesystem(bool total)
{
    int cls_state;

    if (!cl_running->integer) {
        FS_Restart(total);
        // the music folder just moved with the gamedir
        OGG_RestartTrackList();
        return;
    }

    Com_DPrintf("%s(%d)\n", __func__, total);

    // temporary switch to loading state
    cls_state = cls.state;
    if (cls.state >= ca_precached) {
        cls.state = ca_loading;
    }

    Con_Popup(false);

    UI_Shutdown();

    S_StopAllSounds();
    S_FreeAllSounds();

    // write current config before changing game directory
    CL_WriteConfig();

    if (cls.ref_initialized) {
        R_Shutdown(false);

        FS_Restart(total);
        CL_Q3Flush();   // baseq3 may have come or gone

        // Rebuild the music track list before CL_PrepRefresh() below re-issues
        // CS_CDTRACK, or the map would ask the OLD gamedir's list for its track.
        OGG_RestartTrackList();

        R_Init(false);

        SCR_RegisterMedia();
        Con_RegisterMedia();
        UI_Init();
    } else {
        FS_Restart(total);
        CL_Q3Flush();
        OGG_RestartTrackList();
    }

    if (cls_state == ca_disconnected) {
        UI_OpenMenu(UIMENU_DEFAULT);
    } else if (cls_state >= ca_loading && cls_state <= ca_active) {
        CL_LoadState(LOAD_MAP);
        CL_PrepRefresh();
        CL_LoadState(LOAD_SOUNDS);
        CL_RegisterSounds();
        CL_LoadState(LOAD_NONE);
    } else if (cls_state == ca_cinematic) {
        cl.image_precache[0] = R_RegisterPic2(cl.mapname);
    }

    CL_LoadDownloadIgnores();

    // switch back to original state
    cls.state = cls_state;

    Con_Close(false);

    CL_UpdateFrameTimes();

    cvar_modified &= ~CVAR_FILES;
}

void CL_RestartRefresh(bool total)
{
    int cls_state;

    if (!cls.ref_initialized) {
        return;
    }

    // temporary switch to loading state
    cls_state = cls.state;
    if (cls.state >= ca_precached) {
        cls.state = ca_loading;
    }

    Con_Popup(false);

    S_StopAllSounds();

    if (total) {
        IN_Shutdown();
        CL_ShutdownRefresh();
        CL_InitRefresh();
        IN_Init();
    } else {
        UI_Shutdown();
        R_Shutdown(false);
        R_Init(false);
        SCR_RegisterMedia();
        Con_RegisterMedia();
        UI_Init();
    }

    if (cls_state == ca_disconnected) {
        UI_OpenMenu(UIMENU_DEFAULT);
    } else if (cls_state >= ca_loading && cls_state <= ca_active) {
        CL_LoadState(LOAD_MAP);
        CL_PrepRefresh();
        CL_LoadState(LOAD_NONE);
    } else if (cls_state == ca_cinematic) {
        cl.image_precache[0] = R_RegisterPic2(cl.mapname);
    }

    // switch back to original state
    cls.state = cls_state;

    Con_Close(false);

    CL_UpdateFrameTimes();

    cvar_modified &= ~CVAR_FILES;
}

/*
====================
CL_ReloadRefresh

Flush caches and reload all models and textures.
====================
*/
static void CL_ReloadRefresh_f(void)
{
    CL_RestartRefresh(false);
}

/*
====================
CL_RestartRefresh

Perform complete restart of the renderer subsystem.
====================
*/
static void CL_RestartRefresh_f(void)
{
    CL_RestartRefresh(true);
}

// execute string in server command buffer
static void exec_server_string(cmdbuf_t *buf, const char *text)
{
    char *s;

    Cmd_TokenizeString(text, true);

    // execute the command line
    if (!Cmd_Argc()) {
        return;        // no tokens
    }

    Com_DPrintf("stufftext: %s\n", text);

    s = Cmd_Argv(0);

    // handle private client commands
    if (!strcmp(s, "changing")) {
        CL_Changing_f();
        return;
    }
    if (!strcmp(s, "precache")) {
        CL_Precache_f();
        return;
    }

    // forbid nearly every command from demos
    if (cls.demo.playback) {
        if (strcmp(s, "play")) {
            return;
        }
    }

    // execute regular commands
    Cmd_ExecuteCommand(buf);
}

static void cl_player_model_changed(cvar_t *self)
{
    CL_UpdateGunSetting();
}

static void info_hand_changed(cvar_t *self)
{
    CL_UpdateGunSetting();
}

static void cl_gibs_changed(cvar_t *self)
{
    CL_UpdateGibSetting();
}

static void cl_footsteps_changed(cvar_t *self)
{
    CL_UpdateFootstepsSetting();
}

static void cl_predict_changed(cvar_t *self)
{
    CL_UpdatePredictSetting();
}

#if USE_FPS
static void cl_updaterate_changed(cvar_t *self)
{
    CL_UpdateRateSetting();
}
#endif

static inline int fps_to_msec(int fps)
{
#if 0
    return (1000 + fps / 2) / fps;
#else
    return 1000 / fps;
#endif
}

static void warn_on_fps_rounding(cvar_t *cvar)
{
    static bool warned = false;
    int msec, real_maxfps;

    if (cvar->integer <= 0 || cl_warn_on_fps_rounding->integer <= 0)
        return;

    msec = fps_to_msec(cvar->integer);
    if (!msec)
        return;

    real_maxfps = 1000 / msec;
    if (cvar->integer == real_maxfps)
        return;

    Com_WPrintf("%s value `%d' is inexact, using `%d' instead.\n",
                cvar->name, cvar->integer, real_maxfps);
    if (!warned) {
        Com_Printf("(Set `%s' to `0' to disable this warning.)\n",
                   cl_warn_on_fps_rounding->name);
        warned = true;
    }
}

static void cl_sync_changed(cvar_t *self)
{
    CL_UpdateFrameTimes();
}

static void cl_maxfps_changed(cvar_t *self)
{
    CL_UpdateFrameTimes();
    warn_on_fps_rounding(self);
}

// allow downloads to be permanently disabled as a
// protection measure from malicious (or just stupid) servers
// that force downloads by stuffing commands
static void cl_allow_download_changed(cvar_t *self)
{
    if (self->integer == -1) {
        self->flags |= CVAR_ROM;
    }
}

// ugly hack for compatibility
static void cl_chat_sound_changed(cvar_t *self)
{
    if (!*self->string)
        self->integer = 0;
    else if (!Q_stricmp(self->string, "misc/talk.wav"))
        self->integer = 1;
    else if (!Q_stricmp(self->string, "misc/talk1.wav"))
        self->integer = 2;
    else if (!self->integer && !COM_IsUint(self->string))
        self->integer = 1;
}

void cl_timeout_changed(cvar_t *self)
{
    self->integer = 1000 * Cvar_ClampValue(self, 0, 24 * 24 * 60 * 60);
}

/*
=================
CL_UiNewGame_f

THE GAME MENU'S QUAKE II PAGE, ACROSS TWO GAME DIRECTORIES (Matt, 2026-12-18:
"list under episodes Quake2 original Quake2 Rerelease"). The difficulty page
ends on this: it starts the campaign the page picked (_ui_campaign, an alias
such as newgame_mg2), in the game it belongs to (_ui_campaign_game: rerelease,
baseq2 for the original, empty for the one running). Another game first goes
to that game's directory - the server and this client leave, as "connect"
does it, since the directory only changes with neither running, and "game"
restarts the filesystem and runs that game's configs (fs_game_changed) on the
settings this session started with (files.c fs_config_home). Only then is
the campaign queued: its alias may be the new game's own (newgame_mg2 is the
rerelease's default.cfg), and anything behind "game" in the buffer would run
in the middle of those configs. A client command, not the menu's: the
restart takes the menu down and brings it back.
=================
*/
static void CL_UiNewGame_f(void)
{
    char campaign[MAX_QPATH], want[MAX_QPATH];

    Q_strlcpy(campaign, Cvar_VariableString("_ui_campaign"), sizeof(campaign));
    Q_strlcpy(want, Cvar_VariableString("_ui_campaign_game"), sizeof(want));
    if (!campaign[0]) {
        Com_Printf("No campaign picked (_ui_campaign).\n");
        return;
    }

    if (want[0]) {
        // the original game's directory is "" to the filesystem
        const char *dir = Q_stricmp(want, BASEGAME) ? want : "";

        if (Q_stricmp(dir, fs_game->string)) {
            SV_Shutdown("Server was killed.\n", ERR_DISCONNECT);
            CL_Disconnect(ERR_RECONNECT);
            Cvar_SetEx("game", dir, FROM_CONSOLE);  // FROM_CODE would not restart
            if (Q_stricmp(dir, fs_game->string)) {
                Com_WPrintf("Couldn't switch to the %s game directory.\n", want);
                return;
            }
        }
    }

    Cbuf_AddText(&cmd_buffer, va("%s\n", campaign));
}

static const cmdreg_t c_client[] = {
    { "cmd", CL_ForwardToServer_f },
    { "pause", CL_Pause_f },
    { "pingservers", CL_PingServers_f },
    { "skins", CL_Skins_f },
    { "userinfo", CL_Userinfo_f },
    { "snd_restart", CL_RestartSound_f },
    { "play", CL_PlaySound_f, CL_PlaySound_c },
    { "ui_newgame", CL_UiNewGame_f },
    //{ "changing", CL_Changing_f },
    { "disconnect", CL_Disconnect_f },
    { "connect", CL_Connect_f, CL_Connect_c },
    { "followip", CL_FollowIP_f },
    { "passive", CL_PassiveConnect_f },
    { "reconnect", CL_Reconnect_f },
    { "rcon", CL_Rcon_f, CL_Rcon_c },
    //{ "precache", CL_Precache_f },
    { "serverstatus", CL_ServerStatus_f, CL_ServerStatus_c },
    { "ignoretext", CL_IgnoreText_f },
    { "unignoretext", CL_UnIgnoreText_f },
    { "ignorenick", CL_IgnoreNick_f, CL_IgnoreNick_c },
    { "unignorenick", CL_UnIgnoreNick_f, CL_UnIgnoreNick_c },
    { "muzzleoffset", CL_MuzzleOffset_f },
    { "whatisit", CL_WhatIsIt_f },
    { "dumpclients", CL_DumpClients_f },
    { "dumpstatusbar", CL_DumpStatusbar_f },
    { "dumplayout", CL_DumpLayout_f },
    { "writeconfig", CL_WriteConfig_f, CL_WriteConfig_c },
//    { "msgtab", CL_Msgtab_f, CL_Msgtab_g },
    { "vid_restart", CL_RestartRefresh_f },
    { "r_reload", CL_ReloadRefresh_f },

    //
    // forward to server commands
    //
    // the only thing this does is allow command completion
    // to work -- all unknown commands are automatically
    // forwarded to the server
    { "say", NULL, CL_Say_c },
    { "say_team", NULL, CL_Say_c },

    { "wave" }, { "inven" }, { "kill" }, { "use" },
    { "drop" }, { "info" }, { "prog" },
    { "give" }, { "god" }, { "notarget" }, { "noclip" },
    { "invuse" }, { "invprev" }, { "invnext" }, { "invdrop" },
    { "useitem" }, { "taunt" },

    { NULL }
};

/*
=================
CL_InitLocal
=================
*/
static void CL_InitLocal(void)
{
    CL_Q3Live_Init();   // q3connect (q3live.c)
    cvar_t *var;
    int i;

    cls.state = ca_disconnected;
    cls.connect_time -= CONNECT_INSTANT;

    CL_RegisterInput();
    CL_InitDemos();
    LOC_Init();
    LE_Init();
    CL_FlowEditInit();
    CL_InitLevelshots();
    CL_InitDynamicLights();
    CL_InitMapFog();
    CL_InitSkyOverride();
    CL_InitAscii();
    CL_InitEffects();
    CL_InitTEnts();
    Q3P_Init();
    CL_InitDownloads();
    CL_GTV_Init();

    List_Init(&cl_ignore_text);
    List_Init(&cl_ignore_nick);

    Cmd_Register(c_client);

    for (i = 0; i < MAX_LOCAL_SERVERS; i++) {
        var = Cvar_Get(va("adr%i", i), "", CVAR_ARCHIVE);
        var->generator = Com_Address_g;
    }

    //
    // register our variables
    //
    cl_gunalpha = Cvar_Get("cl_gunalpha", "1", 0);
    // the Thunderbolt's electrode arcs, changes a second while it fires
    // (entities.c THE ARCS FLICKER); 10 or less = Quake's, one per 10 Hz frame
    cl_q1_arc_rate = Cvar_Get("cl_q1_arc_rate", "30", CVAR_ARCHIVE);
    // Rerelease muzzle flashes: a starburst model at the muzzle rather than
    // just a dynamic light. Set to 0 for the classic look.
    cl_muzzleflash_models = Cvar_Get("cl_muzzleflash_models", "1", CVAR_ARCHIVE);
    // The flash model is only ~2.3 units across and the rerelease draws it far
    // bigger, so the default scales it up. 12 is the value these were finally
    // tuned to by eye against the rerelease campaign.
    cl_muzzleflash_scale = Cvar_Get("cl_muzzleflash_scale", "12", CVAR_ARCHIVE);
    /* How far along the barrel the OTHER fellow's flash sits.
       22 was measured off a player model in a mirror, and it is right for that
       - but a monster is not a player: the soldier, the gunner and the enforcer
       all hold shorter weapons much closer to the body, and 22 pushed the flash
       out past the end of the gun and sometimes through a wall. 2 keeps it at
       the muzzle on every shape in the game. The default is 22 anyway: it was
       the preferred look in play against the rerelease campaign. Drop it to 2
       if monster flashes are seen floating off the gun or through walls. */
    cl_muzzleflash_world_fwd   = Cvar_Get("cl_muzzleflash_world_fwd", "22", CVAR_ARCHIVE);
    cl_muzzleflash_world_right = Cvar_Get("cl_muzzleflash_world_right", "8", CVAR_ARCHIVE);
    cl_muzzleflash_world_up    = Cvar_Get("cl_muzzleflash_world_up", "8", CVAR_ARCHIVE);
    // Your own player model's flash: 1 puts it on the end of the barrel of the
    // weapon the model is holding, following the weapon's animation (see
    // CL_PlayerGunMuzzle); 0 goes back to the fixed point above, which was
    // dialled in a mirror and sits well in front of most guns seen side-on.
    // Not archived, so the default reaches everyone.
    cl_muzzleflash_world_track = Cvar_Get("cl_muzzleflash_world_track", "1", 0);
    /* The flash is drawn by the effects path, which multiplies the texture by
       prev_adapted_luminance * 500. Entity alpha is the one lever that scales
       that back without touching the shader or the global UBO (whose cvar list
       is a multiple of four and cannot take a single new entry).

       Full alpha here on purpose. Clipping to flat white costs the soft taper,
       which is why the VIEW flash below is held right down - but that argument
       is about a flash filling half the screen. At the distance another
       shooter is actually seen, the hot clipped core IS the read: it is a
       muzzle flash across a room, not a soft glow, and anything dimmer
       disappears against a lit wall. */
    cl_muzzleflash_brightness = Cvar_Get("cl_muzzleflash_brightness", "1", CVAR_ARCHIVE);

    /* The gun in YOUR hands gets its own size and brightness, and it has to.
       The two cvars above are shared by every flash in the world, and the view
       flash is the same world-space model drawn at 1/50th the distance:

         - Size. It sits ~40 units from the camera, not 2000. A monster value
           of 10 puts a 22-unit disc on the end of your own barrel.
         - Brightness. Entity alpha feeds an emission term the shader then
           multiplies by prev_adapted_luminance * 500. Clipped, that term loses
           the texture's alpha gradient, and the gradient IS the soft taper -
           at alpha 1.0, 68% of the flash's pixels measured hard against
           R=255, i.e. a flat orange blob with a hard edge. Small and far away
           that clipping is a hot spark and looks right; filling half the
           screen it looks like a bug. 0.06 keeps the core hot while leaving
           the arms below the clip point, so the taper survives.

       These deliberately do NOT inherit the monster values - making the view
       flash a multiple of them is what produced the blob. */
    cl_muzzleflash_view_size = Cvar_Get("cl_muzzleflash_view_size", "8", CVAR_ARCHIVE);
    cl_muzzleflash_view_brightness = Cvar_Get("cl_muzzleflash_view_brightness", "0.06", CVAR_ARCHIVE);
    /* How long a flash stays up, in milliseconds, for every flash in the world.
       The machinegun fires every 100 ms, so anything at or above that leaves no
       gap between shots and the flash reads as permanently on instead of as a
       flicker - which is exactly what it used to do, because the explosion
       clock's frame is 100 ms and the flash was one frame long. 50 gives an
       even on/off at the machinegun's rate. */
    cl_muzzleflash_time = Cvar_Get("cl_muzzleflash_time", "50", CVAR_ARCHIVE);
    /* Let the flash be a real AREA LIGHT that illuminates the room, on top of
       being an additive overlay. This is the "emissive" behaviour, and it is
       genuinely independent of the soft falloff: the effects hit shader draws
       the flash from base_texture alone and never reads the emissive map, so
       turning this on cannot change the flash's own appearance.

       OFF by default: the dynamic light CL_MuzzleFlash already spawns is
       enough, and this one costs a lot of lights (see below). Turn it on for
       the shaped area light the model gives.

       KNOW WHAT IT COSTS before turning it off is suggested as a fix for
       something else. Light extraction makes ONE LIGHT POLY PER TRIANGLE and
       these models are 48 triangles - 24 of them redundant back-facing
       duplicates - so each shot adds ~48 short-lived area lights. And
       CL_MuzzleFlash already spawns a dynamic light at the same point, so this
       doubles up rather than replacing it. On a weapon that fires every 100 ms
       in a room already near the light budget, that adds up fast. */
    cl_muzzleflash_light = Cvar_Get("cl_muzzleflash_light", "0", CVAR_ARCHIVE);
    // dev aid: "x y z" overrides the built-in muzzle offset for the weapon in
    // hand, so one can be dialled in live instead of rebuilding each time
    cl_muzzleflash_offset = Cvar_Get("cl_muzzleflash_offset", "", 0);
    cl_footsteps = Cvar_Get("cl_footsteps", "1", 0);
    cl_footsteps->changed = cl_footsteps_changed;
    cl_footstep_materials = Cvar_Get("cl_footstep_materials", "1", CVAR_ARCHIVE);
    CL_InitFootsteps();
    cl_noskins = Cvar_Get("cl_noskins", "0", 0);
    cl_noskins->changed = cl_noskins_changed;
    cl_predict = Cvar_Get("cl_predict", "1", 0);
    cl_demosmooth = Cvar_Get("cl_demosmooth", "0.15", 0);
    cl_predict->changed = cl_predict_changed;
    cl_kickangles = Cvar_Get("cl_kickangles", "1", CVAR_CHEAT);
    cl_warn_on_fps_rounding = Cvar_Get("cl_warn_on_fps_rounding", "1", 0);
    // Archived: these are frame-pacing settings a user tunes once, and they were being
    // silently reset to the defaults on every launch.
    cl_maxfps = Cvar_Get("cl_maxfps", "62", CVAR_ARCHIVE);
    cl_cpustats = Cvar_Get("cl_cpustats", "0", 0);
    cl_cpustats_long = Cvar_Get("cl_cpustats_long", "20", 0);
    cl_cpustats_long_work = Cvar_Get("cl_cpustats_long_work", "0", 0);
    cl_maxfps->changed = cl_maxfps_changed;
    cl_async = Cvar_Get("cl_async", "1", CVAR_ARCHIVE);
    cl_async->changed = cl_sync_changed;
    cl_unfocused_fullspeed = Cvar_Get("cl_unfocused_fullspeed", "0", 0);
    cl_unfocused_fullspeed->changed = cl_sync_changed;
    r_maxfps = Cvar_Get("r_maxfps", "0", CVAR_ARCHIVE);
    r_maxfps->changed = cl_maxfps_changed;
    cl_autopause = Cvar_Get("cl_autopause", "1", 0);
    cl_rollhack = Cvar_Get("cl_rollhack", "1", 0);
    cl_noglow = Cvar_Get("cl_noglow", "0", 0);
    cl_nolerp = Cvar_Get("cl_nolerp", "0", 0);

    // hack for timedemo
    com_timedemo->changed = cl_sync_changed;

    CL_UpdateFrameTimes();
    warn_on_fps_rounding(cl_maxfps);
    warn_on_fps_rounding(r_maxfps);

    // -1 auto-detects the encoding a demo was recorded with; otherwise a mask
    // of 1 (original configstring layout) and 2 (original byte model and gun
    // indices), so 0 is fully extended and 3 fully original.
    cl_demo_encoding = Cvar_Get("cl_demo_encoding", "-1", 0);

#if USE_DEBUG
    cl_shownet = Cvar_Get("cl_shownet", "0", 0);
    cl_showmiss = Cvar_Get("cl_showmiss", "0", 0);
    cl_showclamp = Cvar_Get("showclamp", "0", 0);
#endif

    cl_timeout = Cvar_Get("cl_timeout", "120", 0);
    cl_timeout->changed = cl_timeout_changed;
    cl_timeout_changed(cl_timeout);

    rcon_address = Cvar_Get("rcon_address", "", CVAR_PRIVATE);
    rcon_address->generator = Com_Address_g;

	cl_player_model = Cvar_Get("cl_player_model", va("%d", CL_PLAYER_MODEL_FIRST_PERSON), CVAR_ARCHIVE);
	cl_player_model->changed = cl_player_model_changed;
    cl_thirdperson_angle = Cvar_Get("cl_thirdperson_angle", "0", 0);
    cl_thirdperson_range = Cvar_Get("cl_thirdperson_range", "60", 0);

    cl_disable_particles = Cvar_Get("cl_disable_particles", "0", 0);
    cl_disable_explosions = Cvar_Get("cl_disable_explosions", "0", 0);
	cl_explosion_sprites = Cvar_Get("cl_explosion_sprites", "1", 0);
	cl_explosion_frametime = Cvar_Get("cl_explosion_frametime", "20", 0);
    cl_dlight_hacks = Cvar_Get("cl_dlight_hacks", "0", 0);
    // 1 = the violet blaster used by this fork, 0 = stock Quake II RTX orange.
    cl_blaster_color = Cvar_Get("cl_blaster_color", "1", CVAR_ARCHIVE);

    // Same cvar the game DLL registers in InitGame - one name, one object, so
    // the gore setting and the particle trail that goes with it cannot drift
    // apart. Registered here as well so the Options -> Effects toggle works at
    // the main menu, before any game library has been loaded.
    cl_ludicrous_gibs = Cvar_Get("g_ludicrous_gibs", "0", CVAR_ARCHIVE);
    // droplets for each drip of a Quake 1 gib's blood trail (the QuakeC
    // campaign, cl.q1vm), as cl_q3_gib_drops does for Quake III's (Matt, 11-21:
    // "3x as much blood to the quake1 gib trails"); Blood menu
    cl_q1_gib_drops = Cvar_Get("cl_q1_gib_drops", "3", CVAR_ARCHIVE);
    // [Q2RTX] Opacity of EF_SPHERETRANS models (the monster-spawn sphere).
    //
    // LEAVE THIS AT 1 for anything whose material is "kind WATER".
    // reflect_refract.rgen (~1039) does:
    //     if (triangle.alpha < 1.0)
    //         material_id = ... | transparency_kind;
    // so ANY alpha below 1 strips MATERIAL_KIND_WATER off the model and
    // swaps in TRANSP_MODEL - you lose the refraction and get a flat,
    // opaque base texture. That is why this reads as binary: 1 is the
    // see-through water look, anything less is solid.
    //
    // To show MORE of the sphere's own skin, raise base_factor on the
    // material instead:  mat models/items/spawngro2/skin base_factor <n>
    cl_spheretrans_alpha = Cvar_Get("cl_spheretrans_alpha", "1", CVAR_ARCHIVE);
    // 1 = the disruptor wraps its victim in the spawngro sphere; 0 = rogue's
    // original cloud of black particles.
    cl_tracker_bubble = Cvar_Get("cl_tracker_bubble", "1", CVAR_ARCHIVE);
    // How much bigger than the victim's own bounding sphere the shell sits.
    cl_tracker_bubble_scale = Cvar_Get("cl_tracker_bubble_scale", "1.15", CVAR_ARCHIVE);

    // Leave gibs, debris and blood where they land. The game DLL registers the
    // same name in InitGame - one name, one object - and this copy exists so the
    // Effects menu can offer it at the main menu, before any game library is
    // loaded. See KEEP_GIBS() in g_local.h.
    Cvar_Get("g_no_janitor", "0", CVAR_ARCHIVE);

    // Draw blood as shaded, path-traced spheres instead of the flat particle
    // quads. Read once at SPAWN, so flipping it mid-fight leaves the droplets
    // already in the air alone rather than making them change form in place.
    // On by default since 2026-11-20 (Matt's setting).
    cl_blood_spheres = Cvar_Get("cl_blood_spheres", "1", CVAR_ARCHIVE);
    cl_blood_sphere_radius = Cvar_Get("cl_blood_sphere_radius", "1.2", CVAR_ARCHIVE);

    // Twins of the game's weapon-switch cvars, registered here only so the
    // Player Setup menu has something to read before a map is loaded. The game
    // DLL owns the behaviour, and applies it only in `game rerelease`.
    cl_quick_weapon_switch = Cvar_Get("g_quick_weapon_switch", "1", CVAR_ARCHIVE);
    cl_instant_weapon_switch = Cvar_Get("g_instant_weapon_switch", "0", CVAR_ARCHIVE);

    cl_gibs = Cvar_Get("cl_gibs", "1", 0);
    // rerelease misc_flare coronas - the fake lens-flare stars the remaster's
    // maps put on lamps. Off unless the player wants them (Matt, 10-23).
    cl_flares = Cvar_Get("cl_flares", "0", CVAR_ARCHIVE);
    // the flare gun's light on Quake 1's levels (entities.c, MCLASS_FLARE)
    cl_flare_light_q1 = Cvar_Get("cl_flare_light_q1", "2.5", CVAR_ARCHIVE);
    cl_gibs->changed = cl_gibs_changed;

#if USE_FPS
    cl_updaterate = Cvar_Get("cl_updaterate", "0", 0);
    cl_updaterate->changed = cl_updaterate_changed;
#endif

    cl_chat_notify = Cvar_Get("cl_chat_notify", "1", 0);
    cl_chat_sound = Cvar_Get("cl_chat_sound", "1", 0);
    cl_chat_sound->changed = cl_chat_sound_changed;
    cl_chat_sound_changed(cl_chat_sound);
    cl_chat_filter = Cvar_Get("cl_chat_filter", "0", 0);

    cl_disconnectcmd = Cvar_Get("cl_disconnectcmd", "", 0);
    cl_changemapcmd = Cvar_Get("cl_changemapcmd", "", 0);
    cl_beginmapcmd = Cvar_Get("cl_beginmapcmd", "", 0);

    // 0 auto, 34-36 stock Quake II only, PROTOCOL_VERSION_OVERDRIVE Overdrive
    // servers only - see CL_PreferredProtocol. Archived: it is a menu setting.
    cl_protocol = Cvar_Get("cl_protocol", "0", CVAR_ARCHIVE);

    gender_auto = Cvar_Get("gender_auto", "1", CVAR_ARCHIVE);

    cl_vwep = Cvar_Get("cl_vwep", "1", CVAR_ARCHIVE);
    cl_vwep->changed = cl_vwep_changed;

    cl_cinematics = Cvar_Get("cl_cinematics", "1", CVAR_ARCHIVE);
    cl_hd_cinematics = Cvar_Get("cl_hd_cinematics", "1", CVAR_ARCHIVE);
    // the audio device is heard later than we queue it, so the video is held
    // back to meet it. 350ms was tuned by ear against the OpenAL backend
    cl_hd_cinematics_delay = Cvar_Get("cl_hd_cinematics_delay", "350", CVAR_ARCHIVE);

    /* Playback health knobs. Deliberately NOT archived: they are here to diagnose a
       stutter and to A/B the fixes for it, and nothing should carry them into a
       fresh install. See the comments in cin.c.
         catchup 0 - restore the old behaviour of never skipping a late frame
         mipmaps 1 - restore the old full mip chain on every video frame
         stats   1 - print playback health once a second
         chroma  0 - restore the old repeated (blocky) chroma; read every frame */
    cl_hd_cinematics_catchup = Cvar_Get("cl_hd_cinematics_catchup", "1", 0);
    cl_hd_cinematics_mipmaps = Cvar_Get("cl_hd_cinematics_mipmaps", "0", 0);
    cl_hd_cinematics_stats = Cvar_Get("cl_hd_cinematics_stats", "0", 0);
    Cvar_Get("cl_hd_cinematics_chroma", "1", 0);

    allow_download->changed = cl_allow_download_changed;
    cl_allow_download_changed(allow_download);

    //
    // userinfo
    //
    info_password = Cvar_Get("password", "", CVAR_USERINFO);
    info_spectator = Cvar_Get("spectator", "0", CVAR_USERINFO);
    info_name = Cvar_Get("name", "Player", CVAR_USERINFO | CVAR_ARCHIVE);
    info_skin = Cvar_Get("skin", "male/grunt", CVAR_USERINFO | CVAR_ARCHIVE);
    info_rate = Cvar_Get("rate", "5000", CVAR_USERINFO | CVAR_ARCHIVE);
    info_msg = Cvar_Get("msg", "1", CVAR_USERINFO | CVAR_ARCHIVE);
    info_hand = Cvar_Get("hand", "0", CVAR_USERINFO | CVAR_ARCHIVE);
    info_hand->changed = info_hand_changed;
    info_fov = Cvar_Get("fov", "75", CVAR_USERINFO | CVAR_ARCHIVE);
    info_gender = Cvar_Get("gender", "male", CVAR_USERINFO | CVAR_ARCHIVE);
    info_gender->modified = false; // clear this so we know when user sets it manually
    info_uf = Cvar_Get("uf", "", CVAR_USERINFO);
    // 0: picking up a gun never raises it (Quake III's cg_autoswitch 0); 1:
    // each game's own rule. The game reads it (baseq2 p_weapon.c G_AutoSwitch)
    Cvar_Get("cl_autoswitch", "1", CVAR_USERINFO | CVAR_ARCHIVE);

	// Generate a random user name to avoid new users being kicked out of MP servers.
	// The default quake2 config files set the user name to "Player", same as the cvar initialization above.
	if (Q_strcasecmp(info_name->string, "Player") == 0)
	{
		int random_number = Q_rand() % 10000;
		char buf[MAX_CLIENT_NAME];
		Q_snprintf(buf, sizeof(buf), "Player-%04d", random_number);
		Cvar_Set("name", buf);
	}

    //
    // macros
    //
    Cmd_AddMacro("cl_mapname", CL_Mapname_m);
    Cmd_AddMacro("cl_server", CL_Server_m);
    Cmd_AddMacro("cl_timer", CL_Timer_m);
    Cmd_AddMacro("cl_demopos", CL_DemoPos_m);
    Cmd_AddMacro("cl_ups", CL_Ups_m);
    Cmd_AddMacro("cl_fps", CL_Fps_m);
    Cmd_AddMacro("r_fps", R_Fps_m);
    Cmd_AddMacro("cl_mps", CL_Mps_m);   // moves per second
    Cmd_AddMacro("cl_pps", CL_Pps_m);   // packets per second
    Cmd_AddMacro("cl_ping", CL_Ping_m);
    Cmd_AddMacro("cl_lag", CL_Lag_m);
    Cmd_AddMacro("cl_health", CL_Health_m);
    Cmd_AddMacro("cl_ammo", CL_Ammo_m);
    Cmd_AddMacro("cl_armor", CL_Armor_m);
    Cmd_AddMacro("cl_weaponmodel", CL_WeaponModel_m);
	Cmd_AddMacro("cl_cluster", CL_Cluster_m);
	Cmd_AddMacro("cl_clusterthere", CL_ClusterThere_m);
	Cmd_AddMacro("cl_lightpolys", CL_NumLightPolys_m);
	Cmd_AddMacro("cl_material", CL_Material_m);
	Cmd_AddMacro("cl_material_override", CL_Material_Override_m);
	Cmd_AddMacro("cl_viewpos", CL_ViewPos_m);
	Cmd_AddMacro("cl_viewdir", CL_ViewDir_m);
	Cmd_AddMacro("cl_hdr_color", CL_HdrColor_m);
	Cmd_AddMacro("cl_resolution_scale", CL_ResolutionScale_m);
}

/*
==================
CL_CheatsOK
==================
*/
// See the declaration in inc/client/client.h. sv_running covers "+map foo",
// which spawns a local server but has not connected the client back to it yet
// by the time the command line has finished executing.
bool CL_StartupActionPending(void)
{
    return cls.state == ca_disconnected && !sv_running->integer;
}

bool CL_CheatsOK(void)
{
    // can cheat when disconnected or playing a demo
    if (cls.state < ca_connected || cls.demo.playback)
        return true;

    // can't cheat on remote servers
    if (!sv_running->integer)
        return false;

    // developer option
    if (Cvar_VariableInteger("cheats"))
        return true;

    // single player can cheat
    if (cls.state > ca_connected && cl.maxclients == 1)
        return true;

#if USE_MVD_CLIENT
    // can cheat when playing MVD
    if (MVD_GetDemoPercent(NULL, NULL) != -1)
        return true;
#endif

    return false;
}

//============================================================================

/*
==================
CL_Activate
==================
*/
void CL_Activate(active_t active)
{
    if (cls.active != active) {
        Com_DDDPrintf("%s: %u\n", __func__, active);
        cls.active = active;
        cls.disable_screen = 0;
        Key_ClearStates();
        IN_Activate();
        S_Activate();
        CL_UpdateFrameTimes();
    }
}

static void CL_SetClientTime(void)
{
    int prevtime;

    if (com_timedemo->integer) {
        cl.time = cl.servertime;
        cl.lerpfrac = 1.0f;
#if USE_FPS
        cl.keytime = cl.keyservertime;
        cl.keylerpfrac = 1.0f;
#endif
        return;
    }

    prevtime = cl.servertime - CL_FRAMETIME;
    if (cl.time > cl.servertime) {
        SHOWCLAMP(1, "high clamp %i\n", cl.time - cl.servertime);
        cl.time = cl.servertime;
        cl.lerpfrac = 1.0f;
    } else if (cl.time < prevtime) {
        SHOWCLAMP(1, "low clamp %i\n", prevtime - cl.time);
        cl.time = prevtime;
        cl.lerpfrac = 0;
    } else {
        cl.lerpfrac = (cl.time - prevtime) * CL_1_FRAMETIME;
    }

    SHOWCLAMP(2, "time %d %d, lerpfrac %.3f\n",
              cl.time, cl.servertime, cl.lerpfrac);

#if USE_FPS
    prevtime = cl.keyservertime - BASE_FRAMETIME;
    if (cl.keytime > cl.keyservertime) {
        SHOWCLAMP(1, "high keyclamp %i\n", cl.keytime - cl.keyservertime);
        cl.keytime = cl.keyservertime;
        cl.keylerpfrac = 1.0f;
    } else if (cl.keytime < prevtime) {
        SHOWCLAMP(1, "low keyclamp %i\n", prevtime - cl.keytime);
        cl.keytime = prevtime;
        cl.keylerpfrac = 0;
    } else {
        cl.keylerpfrac = (cl.keytime - prevtime) * BASE_1_FRAMETIME;
    }

    SHOWCLAMP(2, "keytime %d %d keylerpfrac %.3f\n",
              cl.keytime, cl.keyservertime, cl.keylerpfrac);
#endif
}

static void CL_MeasureStats(void)
{
    int i;

    if (com_localTime - cls.measure.time < 1000) {
        return;
    }

    // measure average ping
    if (cls.netchan) {
        int ack = cls.netchan->incoming_acknowledged;
        int ping = 0;
        int j, k = 0;

        i = ack - 16 + 1;
        if (i < cl.initialSeq) {
            i = cl.initialSeq;
        }
        for (j = i; j <= ack; j++) {
            client_history_t *h = &cl.history[j & CMD_MASK];
            if (h->rcvd > h->sent) {
                ping += h->rcvd - h->sent;
                k++;
            }
        }

        cls.measure.ping = k ? ping / k : 0;
    }

    // measure main/refresh frame counts
    for (i = 0; i < 4; i++) {
        cls.measure.fps[i] = cls.measure.frames[i];
        cls.measure.frames[i] = 0;
    }

    cls.measure.time = com_localTime;
}

#if USE_AUTOREPLY
static void CL_CheckForReply(void)
{
    if (!cl.reply_delta) {
        return;
    }

    if (cls.realtime - cl.reply_time < cl.reply_delta) {
        return;
    }

    CL_ClientCommand(va("say \"%s\"", com_version->string));

    cl.reply_delta = 0;
}
#endif

static void CL_CheckTimeout(void)
{
    if (NET_IsLocalAddress(&cls.netchan->remote_address)) {
        return;
    }

#if USE_ICMP
    if (cls.errorReceived && com_localTime - cls.netchan->last_received > 5000) {
        Com_Error(ERR_DISCONNECT, "Server connection was reset.");
    }
#endif

    if (cl_timeout->integer && com_localTime - cls.netchan->last_received > cl_timeout->integer) {
        // timeoutcount saves debugger
        if (++cl.timeoutcount > 5) {
            Com_Error(ERR_DISCONNECT, "Server connection timed out.");
        }
    } else {
        cl.timeoutcount = 0;
    }
}

/*
=================
CL_CheckForPause

=================
*/
void CL_CheckForPause(void)
{
    // photo mode over the Quake III podium ended? its screen comes back (ui/q3sp.c)
    UI_SP_PodiumPhotoCheck();

    if (cls.state != ca_active) {
        // only pause when active
        Cvar_Set("cl_paused", "0");
        Cvar_Set("sv_paused", "0");
        return;
    }

    // the Quake III campaign's postgame screen sits over the podium, which
    // has to keep moving (ui/q3sp.c)
    if ((cls.key_dest & KEY_CONSOLE) || ((cls.key_dest & KEY_MENU) && !UI_SP_KeepsGameRunning())) {
        // only pause in single player
        if (cl_paused->integer == 0 && cl_autopause->integer) {
            Cvar_Set("cl_paused", "1");
        }
    } else if (cl_paused->integer == 1) {
        // only resume after automatic pause
        Cvar_Set("cl_paused", "0");
    }

    // hack for demo playback pause/unpause
    if (cls.demo.playback) {
        // don't pause when running timedemo!
        if (cl_paused->integer && !com_timedemo->integer) {
            if (!sv_paused->integer) {
                Cvar_Set("sv_paused", "1");
                IN_Activate();
            }
        } else {
            if (sv_paused->integer) {
                Cvar_Set("sv_paused", "0");
                IN_Activate();
            }
        }
    }
}

typedef enum {
    SYNC_TIMEDEMO,
    SYNC_MAXFPS,
    SYNC_SLEEP_10,
    SYNC_SLEEP_60,
    ASYNC_FULL
} sync_mode_t;

#if USE_DEBUG
static const char *const sync_names[] = {
    "SYNC_TIMEDEMO",
    "SYNC_MAXFPS",
    "SYNC_SLEEP_10",
    "SYNC_SLEEP_60",
    "ASYNC_FULL"
};
#endif

static int ref_msec, phys_msec, main_msec;
static int ref_extra, phys_extra, main_extra;
static sync_mode_t sync_mode;

#define MIN_PHYS_HZ 10
#define MAX_PHYS_HZ 125
#define MIN_REF_HZ MIN_PHYS_HZ
#define MAX_REF_HZ 1000

static int fps_to_clamped_msec(cvar_t *cvar, int min, int max)
{
    if (cvar->integer == 0)
        return fps_to_msec(max);
    else
        return fps_to_msec(Cvar_ClampInteger(cvar, min, max));
}

/*
==================
CL_UpdateFrameTimes

Called whenever async/fps cvars change, but not every frame
==================
*/
void CL_UpdateFrameTimes(void)
{
    if (!cls.state) {
        return; // not yet fully initialized
    }

    phys_msec = ref_msec = main_msec = 0;
    ref_extra = phys_extra = main_extra = 0;

    if (com_timedemo->integer) {
        // timedemo just runs at full speed
        sync_mode = SYNC_TIMEDEMO;
    } else if (cls.active == ACT_MINIMIZED) {
        // run at 10 fps if minimized
        main_msec = fps_to_msec(10);
        sync_mode = SYNC_SLEEP_10;
    } else if ((cls.active == ACT_RESTORED && !cl_unfocused_fullspeed->integer) || cls.state != ca_active) {
        // run at 60 fps if not active
            main_msec = fps_to_msec(60);
            sync_mode = SYNC_SLEEP_60;
    } else if (cl_async->integer > 0) {
        // run physics and refresh separately
        phys_msec = fps_to_clamped_msec(cl_maxfps, MIN_PHYS_HZ, MAX_PHYS_HZ);
        ref_msec = fps_to_clamped_msec(r_maxfps, MIN_REF_HZ, MAX_REF_HZ);
            sync_mode = ASYNC_FULL;
    } else {
        // everything ticks in sync with refresh
        main_msec = fps_to_clamped_msec(cl_maxfps, MIN_PHYS_HZ, MAX_PHYS_HZ);
            sync_mode = SYNC_MAXFPS;
        }

    Com_DDPrintf("%s: mode=%s main_msec=%d ref_msec=%d, phys_msec=%d\n",
                  __func__, sync_names[sync_mode], main_msec, ref_msec, phys_msec);
}

/*
==================
CL_Frame

==================
*/
static int CL_ScaleFrameTime(int msec)
{
    float scale = CL_GetTimeScale();

    if (!msec || scale >= 1.0f)
        return msec;

    return max(1, (int)(msec * scale));
}

static void CL_CpuStatsFrame(void);

unsigned CL_Frame(unsigned msec, int waterLevel)
{
    bool phys_frame = true, ref_frame = true;
    int main_lim, ref_lim, phys_lim;

    time_after_ref = time_before_ref = 0;

    if (!cl_running->integer) {
        return UINT_MAX;
    }

    main_extra += msec;
    cls.realtime += msec;

    /* THE PACING TARGETS ARE COUNTED IN GAME MILLISECONDS, AND BULLET TIME
       SHRINKS THOSE.  Com_Frame has already scaled the msec we were handed by
       CL_GetTimeScale(), so with the item wheel open at quarter speed a real
       16ms frame reaches us as 4 - and gating the refresh on an unscaled
       cl_maxfps would then render one frame in four.  That is a stutter, not
       slow motion.  Scaling the targets by the same factor keeps every tick
       landing at the wall clock rate it would have had anyway; the only thing
       that changes is how much world each one advances.

       A target of 0 means "this mode does not use it" and has to stay 0. */
    main_lim = CL_ScaleFrameTime(main_msec);
    ref_lim  = CL_ScaleFrameTime(ref_msec);
    phys_lim = CL_ScaleFrameTime(phys_msec);

    /* NVIDIA Reflex. This blocks until the driver judges the frame should start, which
       is what stops the CPU queueing frames ahead of the GPU. It MUST come before
       CL_ProcessEvents(), because that is where IN_Frame() samples input - sleeping
       after input sampling would add latency instead of removing it. */
    if (R_LatencySleep) {
        CPUPROF_BEGIN(REFLEX);
        R_LatencySleep();
        CPUPROF_END_WAIT(REFLEX);
    }

    {
        CPUPROF_BEGIN(CL_EVENTS);
        CL_ProcessEvents();
        CPUPROF_END(CL_EVENTS);
    }

    switch (sync_mode) {
    case SYNC_TIMEDEMO:
        // timedemo just runs at full speed
        break;
    case SYNC_SLEEP_10:
        // don't run refresh at all
        ref_frame = false;
        // fall through
    case SYNC_SLEEP_60:
        // run at limited fps if not active
        if (main_extra < main_lim) {
            return main_lim - main_extra;
        }
        break;
    case ASYNC_FULL:
        // run physics and refresh separately
        phys_extra += msec;
        ref_extra += msec;

        if (phys_extra < phys_lim) {
            phys_frame = false;
        } else if (phys_extra > phys_lim * 4) {
            phys_extra = phys_lim;
        }

        if (ref_extra < ref_lim) {
            ref_frame = false;
        } else if (ref_extra > ref_lim * 4) {
            ref_extra = ref_lim;
        }

        // Return immediately if neither physics or refresh are scheduled
        if(!phys_frame && !ref_frame) {
            return min(phys_lim - phys_extra, ref_lim - ref_extra);
        }
        break;
    case SYNC_MAXFPS:
        // everything ticks in sync with refresh
        if (main_extra < main_lim) {
            if (!cl.sendPacketNow) {
                return 0;
            }
            ref_frame = false;
        }
        break;
    }

    Com_DDDDPrintf("main_extra=%d ref_frame=%d ref_extra=%d "
                   "phys_frame=%d phys_extra=%d\n",
                   main_extra, ref_frame, ref_extra,
                   phys_frame, phys_extra);

    // decide the simulation time
    cls.frametime = main_extra * 0.001f;

    if (cls.frametime > 1.0f / 5)
        cls.frametime = 1.0f / 5;

    if (!sv_paused->integer) {
        cl.time += main_extra;
#if USE_FPS
        cl.keytime += main_extra;
#endif
    }

    // read next demo frame
    if (cls.demo.playback) {
        CPUPROF_BEGIN(DEMO);
        CL_DemoFrame(main_extra);
        CPUPROF_END(DEMO);
    }

    CPUPROF_BEGIN(PREDICT);

    // calculate local time
    if (cls.state == ca_active && !sv_paused->integer)
        CL_SetClientTime();

#if USE_AUTOREPLY
    // check for version reply
    CL_CheckForReply();
#endif

    // resend a connection request if necessary
    CL_CheckForResend();

    // a Quake III server joined: its handshake, its map, our packets (q3live.c)
    CL_Q3Live_Frame();

    // read user intentions
    CL_UpdateCmd(main_extra);

    // finalize pending cmd
    phys_frame |= cl.sendPacketNow;
    if (phys_frame) {
        CL_FinalizeCmd();
        phys_extra -= phys_lim;
        M_FRAMES++;

        // don't let the time go too far off
        // this can happen due to cl.sendPacketNow
        if (phys_extra < -phys_lim * 4) {
            phys_extra = 0;
        }
    }

    // send pending cmds
    CL_SendCmd();

    // predict all unacknowledged movements
    CL_PredictMovement();

    Con_RunConsole();

    UI_Frame(main_extra);

    CPUPROF_END(PREDICT);

    if (ref_frame) {
        // update the screen
        if (host_speeds->integer)
            time_before_ref = Sys_Milliseconds();

        // its arcade machine's Quake II (arcade.c): started or stopped, and
        // its newest frame taken for the machine's screen
        CL_Arcade_Frame();

        // Doom 3's game (doom3.c) runs its frame: the scene drawn below
        CL_D3_Frame();

        SCR_UpdateScreen();

        // a levelshot reads back the frame just drawn
        CL_LevelshotFrame();
        // and so does a picture Doom 3's game wants of a view
        CL_D3_ShotFrame();

        if (host_speeds->integer)
            time_after_ref = Sys_Milliseconds();

        ref_extra -= ref_lim;
        R_FRAMES++;

        // update audio after the 3D view was drawn
        {
            CPUPROF_BEGIN(SOUND);
            S_Update();
            CPUPROF_END(SOUND);
        }
        SCR_RunCinematic();

        CL_CpuStatsFrame();
    } else if (sync_mode == SYNC_SLEEP_10) {
        // force audio and effects update if not rendering
        CL_CalcViewValues();
        S_Update();
    }

    // check connection timeout
    if (cls.netchan)
        CL_CheckTimeout();

    C_FRAMES++;

    CL_MeasureStats();

    cls.framecount++;

    main_extra = 0;
    return 0;
}

/*
============
CL_CpuStatsFrame

Closes out one rendered frame of the CPU FRAME PROFILER (inc/common/cpuprof.h).
"other" is wall time between rendered frames that no section claimed.
============
*/
static void CL_CpuStatsFrame(void)
{
    static const char *const names[CPUPROF_COUNT] = {
#define CPUPROF_DO(id, name) name,
        CPUPROF_LIST
#undef CPUPROF_DO
    };
    static uint64_t last_us, second_start_us;
    static uint64_t sum_us[CPUPROF_COUNT + 1], worst_us[CPUPROF_COUNT + 1];
    static uint64_t sum_wall_us, worst_wall_us;
    static int frames, long_frames;
    // the sections' parts (cpuprof.h CPUPROF_DETAIL_LIST), for the third line
    static const char *const detail_names[CPUPROF_DETAIL_COUNT] = {
#define CPUPROF_DD(id, name) name,
        CPUPROF_DETAIL_LIST
#undef CPUPROF_DD
    };
    static uint64_t sum_detail_us[CPUPROF_DETAIL_COUNT];

    const uint64_t now = Sys_Microseconds();
    const uint64_t wall = last_us ? now - last_us : 0;
    last_us = now;
    // the frame's own work: its time less the waits (cpuprof_wait_us), for
    // cl_cpustats_long_work - a GPU-bound frame is long without any CPU spike
    static uint64_t last_wait_us;
    const uint64_t waited = cpuprof_wait_us - last_wait_us;
    last_wait_us = cpuprof_wait_us;
    const uint64_t work = wall > waited ? wall - waited : 0;

    uint64_t frame_us[CPUPROF_COUNT + 1], claimed = 0;
    for (int i = 0; i < CPUPROF_COUNT; i++) {
        frame_us[i] = cpuprof_us[i];
        claimed += cpuprof_us[i];
        cpuprof_us[i] = 0;
    }
    frame_us[CPUPROF_COUNT] = wall > claimed ? wall - claimed : 0;

    // the closed frame for the GPU profiler's CPU breakdown (cpuprof.h), its details
    // and counters with it; those start again from zero
    memcpy(cpuprof_last.us, frame_us, sizeof(cpuprof_last.us));
    memcpy(cpuprof_last.detail_us, cpuprof_detail_us, sizeof(cpuprof_last.detail_us));
    memcpy(cpuprof_last.count, cpuprof_count, sizeof(cpuprof_last.count));
    cpuprof_last.wall_us = wall;
    cpuprof_last.serial++;
    cpuprof_ring[cpuprof_last.serial % CPUPROF_RING] = cpuprof_last;
    memset(cpuprof_detail_us, 0, sizeof(cpuprof_detail_us));
    memset(cpuprof_count, 0, sizeof(cpuprof_count));

    // the files this frame read (cpuprof.h), taken every frame so none carry over
    char files[512];
    cpuprof_take_files(files, sizeof(files));

    if (!cl_cpustats->integer || !wall) {
        second_start_us = now;
        return;
    }

    char buf[512];
    size_t len;

    /* cl_cpustats_long_work 1: long by the CPU's own work (time less waits), not
       frame to frame - mg3/map5 runs GPU-bound at ~25 ms, every frame "long" by
       the clock, while Matt's 23 ms CPU spikes were what to find (2026-12-10).
       Each long frame also lists the parts of its sections (CPULONG parts). */
    const bool by_work = cl_cpustats_long_work && cl_cpustats_long_work->integer;
    if ((by_work ? work : wall) > (uint64_t)(cl_cpustats_long->value * 1000.0f)) {
        long_frames++;
        len = Q_snprintf(buf, sizeof(buf), "CPULONG %.2f ms (work %.2f):", wall * 1e-3, work * 1e-3);
        for (int i = 0; i <= CPUPROF_COUNT && len < sizeof(buf); i++)
            if (frame_us[i] >= 100)
                len += Q_snprintf(buf + len, sizeof(buf) - len, " %s %.2f",
                                  i < CPUPROF_COUNT ? names[i] : "other", frame_us[i] * 1e-3);
        Com_Printf("%s\n", buf);
        len = Q_snprintf(buf, sizeof(buf), "CPULONG parts:");
        for (int i = 0; i < CPUPROF_DETAIL_COUNT && len < sizeof(buf); i++)
            if (cpuprof_last.detail_us[i] >= 100)
                len += Q_snprintf(buf + len, sizeof(buf) - len, " %s %.2f", detail_names[i],
                                  cpuprof_last.detail_us[i] * 1e-3);
        if (len < sizeof(buf))
            len += Q_snprintf(buf + len, sizeof(buf) - len, " | model lights %u, list entries %u, ents %d, dlights %d",
                              cpuprof_last.count[CPUPROF_C_LIGHT_MODEL], cpuprof_last.count[CPUPROF_C_LIGHT_NODES],
                              cl.refdef.num_entities, cl.refdef.num_dlights);
        Com_Printf("%s\n", buf);
        if (files[0])
            Com_Printf("CPULONG files: %s\n", files);
    }

    frames++;
    sum_wall_us += wall;
    for (int i = 0; i <= CPUPROF_COUNT; i++)
        sum_us[i] += frame_us[i];
    for (int i = 0; i < CPUPROF_DETAIL_COUNT; i++)
        sum_detail_us[i] += cpuprof_last.detail_us[i];
    if (wall > worst_wall_us) {
        worst_wall_us = wall;
        memcpy(worst_us, frame_us, sizeof(worst_us));
    }

    if (now - second_start_us < 1000000)
        return;

    len = Q_snprintf(buf, sizeof(buf), "CPUSTATS %d frames avg %.2f ms, %d long |",
                     frames, sum_wall_us * 1e-3 / frames, long_frames);
    for (int i = 0; i <= CPUPROF_COUNT && len < sizeof(buf); i++)
        len += Q_snprintf(buf + len, sizeof(buf) - len, " %s %.2f",
                          i < CPUPROF_COUNT ? names[i] : "other", sum_us[i] * 1e-3 / frames);
    // scene size on the last frame, to tell accumulation from scene content
    if (len < sizeof(buf))
        len += Q_snprintf(buf + len, sizeof(buf) - len, " | ents %d parts %d dlights %d blood %d",
                          cl.refdef.num_entities, cl.refdef.num_particles,
                          cl.refdef.num_dlights, cl.refdef.num_blood_spheres);
    Com_Printf("%s\n", buf);

    len = Q_snprintf(buf, sizeof(buf), "CPUSTATS worst %.2f ms |", worst_wall_us * 1e-3);
    for (int i = 0; i <= CPUPROF_COUNT && len < sizeof(buf); i++)
        len += Q_snprintf(buf + len, sizeof(buf) - len, " %s %.2f",
                          i < CPUPROF_COUNT ? names[i] : "other", worst_us[i] * 1e-3);
    Com_Printf("%s\n", buf);

    /* the parts of those sections, averaged the same way (issue #31: which part
       of a Quake III map's frame is the CPU's, from the log alone - the
       profiler's key shows them too, but only on the screen) */
    len = Q_snprintf(buf, sizeof(buf), "CPUSTATS detail |");
    for (int i = 0; i < CPUPROF_DETAIL_COUNT && len < sizeof(buf); i++)
        len += Q_snprintf(buf + len, sizeof(buf) - len, " %s %.2f", detail_names[i],
                          sum_detail_us[i] * 1e-3 / frames);
    Com_Printf("%s\n", buf);
    memset(sum_detail_us, 0, sizeof(sum_detail_us));

    // 2: also dump the GPU per-pass averages, so both sides share a timeline
    if (cl_cpustats->integer >= 2)
        Cbuf_AddText(&cmd_buffer, "profiler_dump\n");

    memset(sum_us, 0, sizeof(sum_us));
    sum_wall_us = worst_wall_us = 0;
    frames = long_frames = 0;
    second_start_us = now;
}

/*
============
CL_ProcessEvents
============
*/
bool CL_ProcessEvents(void)
{
    if (!cl_running->integer) {
        return false;
    }

    CL_RunRefresh();

    IN_Frame();

    NET_GetPackets(NS_CLIENT, CL_PacketEvent);

    // process console and stuffed commands
    Cbuf_Execute(&cmd_buffer);
    Cbuf_Execute(&cl_cmdbuf);

    HTTP_RunDownloads();

    CL_GTV_Run();

    return cl.sendPacketNow;
}

//============================================================================

/*
====================
CL_Init
====================
*/
void CL_Init(void)
{
    if (dedicated->integer) {
        return; // nothing running on the client
    }

    if (cl_running->integer) {
        return;
    }

    // all archived variables will now be loaded

    // start with full screen console
    cls.key_dest = KEY_CONSOLE;

#ifdef _WIN32
    CL_InitRefresh();
    Com_StartupMark("renderer");
    S_Init();   // sound must be initialized after window is created
    Com_StartupMark("sound");
#else
    S_Init();
    Com_StartupMark("sound");
    CL_InitRefresh();
    Com_StartupMark("renderer");
#endif

    CL_InitLocal();
    CL_D3_Init();
    CL_Arcade_Init();
    IN_Init();

#if USE_ZLIB
    Q_assert(inflateInit2(&cls.z, -MAX_WBITS) == Z_OK);
#endif

    CL_LoadDownloadIgnores();

    HTTP_Init();

    UI_OpenMenu(UIMENU_DEFAULT);

    Con_PostInit();
    Con_RunConsole();

    cl_cmdbuf.from = FROM_STUFFTEXT;
    cl_cmdbuf.text = cl_cmdbuf_text;
    cl_cmdbuf.maxsize = sizeof(cl_cmdbuf_text);
    cl_cmdbuf.exec = exec_server_string;

    Cvar_Set("cl_running", "1");
}

/*
===============
CL_Shutdown

FIXME: this is a callback from Com_Quit and Com_Error.  It would be better
to run quit through here before the final handoff to the sys code.
===============
*/
void CL_Shutdown(void)
{
    static bool isdown = false;

    if (isdown) {
        Com_Printf("CL_Shutdown: recursive shutdown\n");
        return;
    }
    isdown = true;

    if (!cl_running || !cl_running->integer) {
        return;
    }

    // a levelshot run's sky and guns are not the player's, and must not be
    // what CL_WriteConfig below saves; the renderer is still up here for the
    // sky cvars' callbacks
    CL_ShutdownLevelshots();

    CL_GTV_Shutdown();

    CL_Disconnect(ERR_FATAL);

    // the arcade machine's Quake II (arcade.c), and Doom 3's engine
    // (doom3.c): it writes its config and stops for good
    CL_Arcade_Shutdown();
    CL_D3_Shutdown();

#if USE_ZLIB
    inflateEnd(&cls.z);
#endif

    HTTP_Shutdown();
    S_Shutdown();
    IN_Shutdown();
    Con_Shutdown();
    CL_ShutdownRefresh();
    CL_WriteConfig();

    memset(&cls, 0, sizeof(cls));

    Cvar_Set("cl_running", "0");

    isdown = false;
}

