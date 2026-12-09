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

#include "server.h"
#include "shared/q3huff.h"

/*
===============================================================================

OPERATOR CONSOLE ONLY COMMANDS

These commands can only be entered from stdin or by a remote operator datagram
===============================================================================
*/

/*
====================
SV_SetMaster_f

Specify a list of master servers
====================
*/
static void SV_SetMaster_f(void)
{
    netadr_t adr;
    int     i, total;
    char    *s;
    master_t *m;

#if USE_CLIENT
    // only dedicated servers send heartbeats
    if (!dedicated->integer) {
        Com_Printf("Only dedicated servers use masters.\n");
        return;
    }
#endif

    // free old masters
    for (i = 0; i < MAX_MASTERS; i++) {
        Z_Free(sv_masters[i].name);
    }
    memset(&sv_masters, 0, sizeof(sv_masters));

    total = 0;
    for (i = 1; i < Cmd_Argc(); i++) {
        if (total == MAX_MASTERS) {
            Com_Printf("Too many masters.\n");
            break;
        }

        s = Cmd_Argv(i);
        if (!NET_StringToAdr(s, &adr, PORT_MASTER)) {
            Com_Printf("Couldn't resolve master: %s\n", s);
            memset(&adr, 0, sizeof(adr));
        } else {
            Com_Printf("Master server at %s.\n", NET_AdrToString(&adr));
        }

        m = &sv_masters[total++];
        m->name = Z_CopyString(s);
        m->adr = adr;
        m->last_ack = 0;
        m->last_resolved = time(NULL);
    }

    if (total) {
        // make sure the server is listed public
        Cvar_Set("public", "1");

        svs.last_heartbeat = svs.realtime - HEARTBEAT_SECONDS * 1000;
        svs.heartbeat_index = 0;
    }
}

static void SV_ListMasters_f(void)
{
    const char *msg;
    int i;

    if (!sv_masters[0].name) {
        Com_Printf("There are no masters.\n");
        return;
    }

    Com_Printf("num hostname              lastmsg address\n"
               "--- --------------------- ------- ---------------------\n");
    for (i = 0; i < MAX_MASTERS; i++) {
        master_t *m = &sv_masters[i];
        if (!m->name) {
            break;
        }
        if (!svs.initialized) {
            msg = "down";
        } else if (!m->last_ack) {
            msg = "never";
        } else {
            msg = va("%u", svs.realtime - m->last_ack);
        }
        Com_Printf("%3d %-21.21s %7s %-21s\n", i + 1, m->name, msg, NET_AdrToString(&m->adr));
    }
}

client_t *SV_GetPlayer(const char *s, bool partial)
{
    client_t    *other, *match;
    int         i, count;

    if (!s[0]) {
        return NULL;
    }

    // numeric values are just slot numbers
    if (COM_IsUint(s)) {
        i = atoi(s);
        if (i < 0 || i >= sv_maxclients->integer) {
            Com_Printf("Bad client slot number: %d\n", i);
            return NULL;
        }

        other = &svs.client_pool[i];
        if (other->state <= cs_zombie) {
            Com_Printf("Client slot %d is not active.\n", i);
            return NULL;
        }
        return other;
    }

    // check for exact name match
    FOR_EACH_CLIENT(other) {
        if (other->state <= cs_zombie) {
            continue;
        }
        if (!strcmp(other->name, s)) {
            return other;
        }
    }

    if (!partial) {
        Com_Printf("Userid '%s' is not on the server.\n", s);
        return NULL;
    }

    // check for partial, case insensitive name match
    match = NULL;
    count = 0;
    FOR_EACH_CLIENT(other) {
        if (other->state <= cs_zombie) {
            continue;
        }
        if (!Q_stricmp(other->name, s)) {
            return other; // exact match
        }
        if (Q_stristr(other->name, s)) {
            match = other; // partial match
            count++;
        }
    }

    if (!match) {
        Com_Printf("No clients matching '%s' found.\n", s);
        return NULL;
    }

    if (count > 1) {
        Com_Printf("'%s' matches multiple clients.\n", s);
        return NULL;
    }

    return match;
}

static void SV_Player_g(genctx_t *ctx)
{
    client_t *cl;

    if (!svs.initialized) {
        return;
    }

    FOR_EACH_CLIENT(cl)
        if (cl->state > cs_zombie)
            Prompt_AddMatch(ctx, cl->name);
}

static void SV_SetPlayer_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        SV_Player_g(ctx);
    }
}

/*
==================
SV_SetPlayer

Sets sv_client and sv_player to the player with idnum Cmd_Argv(1)
==================
*/
static bool SV_SetPlayer(void)
{
    client_t    *cl;

    cl = SV_GetPlayer(Cmd_Argv(1), sv_enhanced_setplayer->integer);
    if (!cl) {
        return false;
    }

    sv_client = cl;
    sv_player = sv_client->edict;
    return true;
}

//=========================================================

/*
======================
SV_Map

  the full syntax is:

  map [*]<map>$<startspot>+<nextserver>

command from the console or progs.
Map can also be a.cin, .pcx, or .dm2 file
Nextserver is used to allow a cinematic to play, then proceed to
another level:

    map tram.cin+jail_e3
======================
*/

static void abort_func(void *arg)
{
    CM_FreeMap(arg);
}

/*
A Quake III arena has deathmatch starts only, and single player deletes those, so
from a single-player game "map q3dm0" had nowhere to put the player (Matt,
2026-11-16: base1 -> q3dm0 -> "Couldn't find spawn point"). Quake III has no
single-player mode either: SV_Map starts such a game as deathmatch, for that game
only (Cmd_SetGameCvar). Coop is left alone. The latched values count, as
SV_InitGame applies them.
*/
static bool SV_SinglePlayerMode(void)
{
    cvar_t *dm = Cvar_FindVar("deathmatch");
    cvar_t *co = Cvar_FindVar("coop");
    const char *dm_s = dm ? (dm->latched_string ? dm->latched_string : dm->string) : "1";
    const char *co_s = co ? (co->latched_string ? co->latched_string : co->string) : "0";

    return !atoi(dm_s) && !atoi(co_s);
}

// the map SV_Q1Demo_f / SV_Q3Demo_f is starting is for a demo
static bool sv_q1demo_next;
static bool sv_q3demo_next;
static bool sv_q3live_next;     // ...a Quake III server's (SV_PlayQ3Live)

static void SV_Map(bool restart)
{
    mapcmd_t    cmd;
    const bool  q1demo = sv_q1demo_next;
    const bool  q3demo = sv_q3demo_next;

    sv_q1demo_next = false;
    sv_q3demo_next = false;
    if (!q1demo) {
        // a demo that never got to its map is not this map's
        cvar_t *demo = Cvar_FindVar("g_q1_demo");
        if (demo && demo->string[0])
            Cvar_Set("g_q1_demo", "");
    }
    if (!q3demo) {
        cvar_t *demo = Cvar_FindVar("g_q3_demo");
        if (demo && demo->string[0])
            Cvar_Set("g_q3_demo", "");
    }
#if USE_CLIENT
    // another game than a Quake III server's map: we leave that server
    if (!sv_q3live_next)
        CL_Q3Live_Disconnect();
    sv_q3live_next = false;
#endif

    memset(&cmd, 0, sizeof(cmd));

    // save the mapcmd
    if (Cmd_ArgvBuffer(1, cmd.buffer, sizeof(cmd.buffer)) >= sizeof(cmd.buffer)) {
        Com_Printf("Refusing to process oversize level string.\n");
        return;
    }

    if (!SV_ParseMapCmd(&cmd))
        return;

    // save pending CM to be freed later if ERR_DROP is thrown
    Com_AbortFunc(abort_func, &cmd.cm);

    // a single-player game going to a Quake III arena: a new game, as deathmatch
    const bool q3_arena = cmd.state == ss_game && cmd.cm.cache && cmd.cm.cache->q3;
    if (q3_arena && SV_SinglePlayerMode())
        restart = true;

    // wipe savegames
    cmd.endofunit |= restart;

    SV_AutoSaveBegin(&cmd);

    // any error will drop from this point
    if ((sv.state != ss_game && sv.state != ss_pic && sv.state != ss_cinematic) || restart) {
        // the mode a Quake III arena was given last game, back to the player's
        Cmd_RestoreGameCvars();

        // a Quake 1 demo plays as one player's single-player game, whatever
        // the player last set up - for this game only (SV_Q1Demo_f)
        if (q1demo) {
            Cmd_SetGameCvar("deathmatch", "0");
            Cmd_SetGameCvar("coop", "0");
            Cmd_SetGameCvar("maxclients", "1");
        }

        // a Quake III demo plays on its arena as a deathmatch - Quake III's
        // guns, Team Arena's HUD - with no one else in it (SV_Q3Demo_f;
        // maxclients 1 becomes deathmatch's least, 8)
        if (q3demo) {
            Cmd_SetGameCvar("deathmatch", "1");
            Cmd_SetGameCvar("coop", "0");
            Cmd_SetGameCvar("ctf", "0");
            Cmd_SetGameCvar("maxclients", "1");
        }

        if (q3_arena && SV_SinglePlayerMode()) {
            Com_Printf("%s is a Quake III arena: playing it as deathmatch.\n", cmd.server);
            Cmd_SetGameCvar("deathmatch", "1");
        }

        SV_InitGame(MVD_SPAWN_DISABLED);    // the game is just starting
    }

    // clear pending CM
    Com_AbortFunc(NULL, NULL);

    qboolean isMGUMap = (qboolean)Q_strHas(cmd.buffer, "mgu");

    SV_SpawnServer(&cmd, isMGUMap);

	// In order to make the autosaves save player locations where they have entered the level,
	// we need to defer the call to SV_AutoSaveEnd until the client has connected and 
	// initialized their edict. That happens in SV_Begin_f (user.c).
	// Only do this in local single player mode for safety.
	if (sv_maxclients->integer == 1 && !dedicated->integer && !SV_NoSaveGames())
	{
		sv_pending_autosave = true;
	}
	else
	{
		sv_pending_autosave = false;
		SV_AutoSaveEnd();
	}
}

/*
==================
SV_DemoMap_f

Puts the server in demo mode on a specific map/cinematic
==================
*/
static void SV_DemoMap_f(void)
{
    Com_Printf("'%s' command is no longer supported.\n", Cmd_Argv(0));
#if USE_CLIENT
    Com_Printf("To play a client demo, use 'demo' command instead.\n");
#endif
#if USE_MVD_CLIENT
    Com_Printf("To play a MVD, use 'mvdplay' command.\n");
#endif
}

/*
==================
SV_GameMap_f

Saves the state of the map just being exited and goes to a new map.

If the initial character of the map string is '*', the next map is
in a new unit, so the current savegame directory is cleared of
map files.

Example:

*inter.cin+jail

Clears the archived maps, plays the inter.cin cinematic, then
goes to map jail.bsp.
==================
*/
static void SV_GameMap_f(void)
{
    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s <mapname>\n", Cmd_Argv(0));
        return;
    }

#if !USE_CLIENT
    // admin option to reload the game DLL or entire server
    if (sv_recycle->integer > 0) {
        if (sv_recycle->integer > 1) {
            Com_Quit(NULL, ERR_RECONNECT);
        }
        SV_Map(true);
        return;
    }
#endif

    SV_Map(false);
}

static int should_really_restart(void)
{
    static bool warned;

    if (sv.state != ss_game && sv.state != ss_pic && sv.state != ss_cinematic)
        return 1;   // the game is just starting

#if !USE_CLIENT
    if (sv_recycle->integer)
        return 1;   // there is recycle pending
#endif

    if (Cvar_CountLatchedVars())
        return 1;   // there are latched cvars

    if (!strcmp(Cmd_Argv(2), "force"))
        return 1;   // forced restart

    if (sv_allow_map->integer == 1)
        return 1;   // `map' warning disabled

    if (sv_allow_map->integer != 0)
        return 0;   // turn `map' into `gamemap'

    Com_Printf(
        "Using 'map' will cause full server restart. "
        "Use 'gamemap' for changing maps.\n");

    if (!warned) {
        Com_Printf(
            "(You can set 'sv_allow_map' to 1 if you wish to permanently "
            "disable this warning. To force restart for a single invocation "
            "of this command, use 'map <mapname> force')\n");
        warned = true;
    }

    return -1;  // ignore this command
}

/*
==================
SV_Map_f

Goes directly to a given map without any savegame archiving.
For development work
==================
*/
static void SV_Map_f(void)
{
    int res;

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <mapname>\n", Cmd_Argv(0));
        return;
    }

    res = should_really_restart();
    if (res < 0)
        return;

    SV_Map(res);
}

/*
==================
SV_Q1Demo_f

q1demo id1/<episode>/<name>.dem

One of Quake 1's demos, played on the map it was recorded on: the map is read
out of the demo's first message (svc_serverinfo), started as a one-player
game, and the game plays the demo back on it (baseq2 g_q1demo.c). The attract
loop's Quake 1 entries (Com_StartAttractLoop). When it ends, nextserver runs,
as after a .dm2.
==================
*/
// false: it can't be played (why printed); also the attract loop's, which
// goes on to the next demo then (common.c Com_AttractNext)
bool SV_PlayQ1Demo(const char *name)
{
    char        path[MAX_QPATH], episode[16], map[MAX_QPATH], q2map[MAX_QPATH];
    byte        *buf;
    int         len, i;

    Q_strlcpy(path, name, sizeof(path));
    if (!*COM_FileExtension(path))
        Q_strlcat(path, ".dem", sizeof(path));

    // the episode the demo plays in: its models, sounds and map
    const char *s = path;
    if (Q_strncasecmp(s, "id1/", 4) || !strchr(s + 4, '/')) {
        Com_Printf("%s: give the demo as id1/<episode>/<name>.dem\n", "q1demo");
        return false;
    }
    s += 4;
    len = strchr(s, '/') - s;
    if (len <= 0 || len >= (int)sizeof(episode)) {
        Com_Printf("%s: bad episode in %s\n", "q1demo", path);
        return false;
    }
    memcpy(episode, s, len);
    episode[len] = 0;
    if (!Cvar_VariableInteger(va("fs_quake1_%s", episode))) {
        Com_Printf("%s: Quake 1's %s is not installed\n", "q1demo", episode);
        return false;
    }

    len = FS_LoadFile(path, (void **)&buf);
    if (len < 0 || !buf) {
        Com_Printf("%s: couldn't load %s\n", "q1demo", path);
        return false;
    }

    // the header's CD track line, then the first block: its length, the view
    // angles, then the message - the server's version print, then serverinfo
    map[0] = 0;
    for (i = 0; i < len && i < 16 && buf[i] != '\n'; i++)
        ;
    if (i < len && buf[i] == '\n' && i + 1 + 16 <= len) {
        const byte *b = buf + i + 1;
        int msglen = b[0] | (b[1] << 8) | (b[2] << 16) | ((unsigned)b[3] << 24);
        const byte *m = b + 16, *end = m + msglen;
        if (msglen > 0 && end <= buf + len) {
            while (m < end) {
                int svc = *m++;
                if (svc == 8 || svc == 9) {             // svc_print, svc_stufftext
                    while (m < end && *m)
                        m++;
                    m++;
                } else if (svc == 11) {                 // svc_serverinfo
                    if (m + 6 > end || (m[0] | (m[1] << 8)) != 15)
                        break;                          // protocol 15 only
                    m += 6;                             // protocol, maxclients, gametype
                    while (m < end && *m)               // the level's name
                        m++;
                    m++;
                    // the first model is the map: "maps/e1m3.bsp"
                    const byte *name = m;
                    while (m < end && *m)
                        m++;
                    if (m < end && m - name < MAX_QPATH) {
                        char bsp[MAX_QPATH];
                        memcpy(bsp, name, m - name);
                        bsp[m - name] = 0;
                        COM_StripExtension(map, COM_SkipPath(bsp), sizeof(map));
                    }
                    break;
                } else {
                    break;
                }
            }
        }
    }
    FS_FreeFile(buf);

    if (!map[0]) {
        Com_Printf("%s: %s is not a Quake 1 demo this can play\n", "q1demo", path);
        return false;
    }

    // the episode's maps are q1/<map>, and q1/<episode>/<map> for the add-ons
    if (!Q_stricmp(episode, "id1"))
        Q_snprintf(q2map, sizeof(q2map), "q1/%s", map);
    else
        Q_snprintf(q2map, sizeof(q2map), "q1/%s/%s", episode, map);
    if (!FS_FileExistsEx(va("maps/%s.bsp", q2map), 0)) {
        Com_Printf("%s: %s's map %s isn't there\n", "q1demo", path, q2map);
        return false;
    }

    Com_Printf("Quake 1 demo %s on %s\n", path, q2map);
    Cvar_Set("g_q1_demo", path);
    sv_q1demo_next = true;
    Cmd_TokenizeString(va("map %s force", q2map), false);
    SV_Map(true);
    return true;
}

static void SV_Q1Demo_f(void)
{
    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s id1/<episode>/<demo>[.dem]\n", Cmd_Argv(0));
        return;
    }
    SV_PlayQ1Demo(Cmd_Argv(1));
}

/*
==================
SV_Q3Demo_f

q3demo <path>.dm_48

A Quake III demo - protocol 48, as Team Arena's own MPDEMO1 and MPDEMO2
(missionpack/demos) are - played on the arena it was recorded on: the map is
the "mapname" in the serverinfo, the first configstring of the demo's first
message (the gamestate), started as a deathmatch with no one else in it, and
the game plays the demo back on it (baseq2 g_q3demo.c). The attract loop's
Team Arena entries (Com_StartAttractLoop). When it ends, nextserver runs, as
after a .dm2.
==================
*/
bool SV_PlayQ3Demo(const char *name)
{
    static q3huff_tree_t    tree;
    static bool             tree_built;
    char        path[MAX_QPATH], map[MAX_QPATH];
    byte        *buf, *first = NULL;
    int         len;

    Q_strlcpy(path, name, sizeof(path));
    if (!*COM_FileExtension(path))
        Q_strlcat(path, ".dm_48", sizeof(path));
    if (Q3Huff_DemoProtocol(path) <= 0) {
        Com_Printf("q3demo: %s is not a Quake III demo (.dm3, .dm_48, .dm_66, .dm_68)\n", path);
        return false;
    }
    if (!Cvar_VariableInteger("fs_quake3")) {
        Com_Printf("%s: Quake III Arena is not installed\n", "q3demo");
        return false;
    }
    if (!Q_strncasecmp(path, "missionpack/", 12) && !Cvar_VariableInteger("fs_quake3_ta")) {
        Com_Printf("%s: Quake III Team Arena is not installed\n", "q3demo");
        return false;
    }

    len = FS_LoadFile(path, (void **)&buf);
    if (len < 0 || !buf) {
        Com_Printf("%s: couldn't load %s\n", "q3demo", path);
        return false;
    }

    // the first block: [sequence][length], then the message - not Huffman
    // coded in protocol 46/48, and every read up to the first entity baseline
    // starts on a byte, so it reads as bytes: the reliable acknowledge,
    // svc_gamestate (2), the command sequence, then svc_configstring (3)
    // [short index][string]... from 0, the serverinfo. From protocol 66 each
    // of those bytes is a Huffman code (q3huff.h): decoded first, as far as
    // they go as bytes, they read the same
    map[0] = 0;
    if (len >= 8 + 9) {
        int msglen = buf[4] | (buf[5] << 8) | (buf[6] << 16) | ((unsigned)buf[7] << 24);
        const byte *m = buf + 8, *end = m + msglen;

        if (msglen > 0 && end <= buf + len && Q3Huff_DemoProtocol(path) >= Q3HUFF_PROTOCOL) {
            int n;

            if (!tree_built) {
                Q3Huff_Build(&tree);
                tree_built = true;
            }
            first = Z_Malloc(MAX_INFO_STRING * 4);
            n = Q3Huff_DecodeBytes(&tree, m, msglen, first, MAX_INFO_STRING * 4);
            m = first;
            end = first + n;
            msglen = n;
        }

        // the reliable acknowledge first, but in 1.09's .dm3
        int skip = Q3Huff_DemoProtocol(path) == Q3HUFF_DM3_PROTOCOL ? 0 : 4;

        if (msglen > skip + 5 && end <= buf + len && m[skip] == 2) {
            m += skip + 5;
            while (m + 3 <= end && *m == 3) {
                int index = (short)(m[1] | (m[2] << 8));
                const byte *s = m + 3;

                m = s;
                while (m < end && *m)
                    m++;
                if (m >= end)
                    break;
                if (index == 0) {
                    char info[MAX_INFO_STRING];
                    size_t n = min((size_t)(m - s), sizeof(info) - 1);

                    memcpy(info, s, n);
                    info[n] = 0;
                    Q_strlcpy(map, Info_ValueForKey(info, "mapname"), sizeof(map));
                    break;
                }
                m++;
            }
        }
    }
    Z_Free(first);
    FS_FreeFile(buf);

    if (!map[0] || strchr(map, '/') || strchr(map, '\\') || strstr(map, "..")) {
        Com_Printf("%s: %s is not a Quake III demo this can play\n", "q3demo", path);
        return false;
    }
    if (!FS_FileExistsEx(va("maps/%s.bsp", map), 0)) {
        Com_Printf("%s: %s's map %s isn't there\n", "q3demo", path, map);
        return false;
    }

    Com_Printf("Quake III demo %s on %s\n", path, map);
    Cvar_Set("g_q3_demo", path);
    sv_q3demo_next = true;
    Cmd_TokenizeString(va("map %s force", map), false);
    SV_Map(true);
    return true;
}

/*
A QUAKE III SERVER JOINED (client/q3live.c): its map, as a game here that
the Quake III demo player runs live (baseq2 g_q3demo.c LIVE) - one player,
the world only from the server. False when the map isn't here.
*/
bool SV_PlayQ3Live(const char *map)
{
    if (!map[0] || strchr(map, '/') || strchr(map, '\\') || strstr(map, "..") ||
        !FS_FileExistsEx(va("maps/%s.bsp", map), 0))
        return false;

    Cvar_Set("g_q3_demo", "live");
    sv_q3demo_next = true;
    sv_q3live_next = true;
    Cmd_TokenizeString(va("map %s force", map), false);
    SV_Map(true);
    return true;
}

static void SV_Q3Demo_f(void)
{
    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s <demo>.dm3|.dm_48|.dm_66|.dm_68\n", Cmd_Argv(0));
        return;
    }
    SV_PlayQ3Demo(Cmd_Argv(1));
}

static void SV_Map_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        FS_File_g("maps", ".bsp", FS_SEARCH_STRIPEXT, ctx);
    }
}

static void SV_DumpEnts_f(void)
{
    bsp_t *c = sv.cm.cache;
    char buffer[MAX_OSPATH];

    if (!c || !c->entitystring) {
        Com_Printf("No map loaded.\n");
        return;
    }

    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s <filename>\n", Cmd_Argv(0));
        return;
    }

    if (FS_EasyWriteFile(buffer, sizeof(buffer), FS_MODE_WRITE,
                         "maps/", Cmd_Argv(1), ".ent", c->entitystring, c->numentitychars)) {
        Com_Printf("Dumped entity string to %s\n", buffer);
    }
}

//===============================================================

static int addr_bits(netadrtype_t type)
{
    return (type == NA_IP6) ? 128 : 32;
}

static void make_mask(netadr_t *mask, netadrtype_t type, int bits);

/*
==================
SV_Kick_f

Kick a user off of the server
==================
*/
static void SV_Kick_f(void)
{
    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }

    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s <userid>\n", Cmd_Argv(0));
        return;
    }

    if (!SV_SetPlayer())
        return;

    SV_DropClient(sv_client, "?was kicked");
    sv_client->lastmessage = svs.realtime;    // min case there is a funny zombie

    // optionally ban their IP address
    if (!strcmp(Cmd_Argv(0), "kickban")) {
        netadr_t *addr = &sv_client->netchan->remote_address;
        if (addr->type == NA_IP || addr->type == NA_IP6) {
            addrmatch_t *match = Z_Malloc(sizeof(*match));
            match->addr = *addr;
            make_mask(&match->mask, addr->type, addr->type == NA_IP6 ? 64 : 32);
            match->hits = 0;
            match->time = 0;
            match->comment[0] = 0;
            List_Append(&sv_banlist, &match->entry);
        }
    }

    sv_client = NULL;
    sv_player = NULL;
}

static void dump_clients(void)
{
    client_t    *client;

    Com_Printf(
        "num score ping name            lastmsg address                rate pr fps\n"
        "--- ----- ---- --------------- ------- --------------------- ----- -- ---\n");
    FOR_EACH_CLIENT(client) {
        Com_Printf("%3i %5i ", client->number,
                   client->edict->client->ps.stats[STAT_FRAGS]);

        switch (client->state) {
        case cs_zombie:
            Com_Printf("ZMBI ");
            break;
        case cs_assigned:
            Com_Printf("ASGN ");
            break;
        case cs_connected:
        case cs_primed:
            if (client->download) {
                Com_Printf("DNLD ");
            } else if (client->http_download) {
                Com_Printf("HTTP ");
            } else if (client->state == cs_connected) {
                Com_Printf("CNCT ");
            } else {
                Com_Printf("PRIM ");
            }
            break;
        default:
            Com_Printf("%4i ", client->ping < 9999 ? client->ping : 9999);
            break;
        }

        Com_Printf("%-15.15s ", client->name);
        Com_Printf("%7u ", svs.realtime - client->lastmessage);
        Com_Printf("%-21s ", NET_AdrToString(
                       &client->netchan->remote_address));
        Com_Printf("%5i ", client->rate);
        Com_Printf("%2i ", client->protocol);
        Com_Printf("%3i ", client->moves_per_sec);
        Com_Printf("\n");
    }
}

static void dump_versions(void)
{
    client_t    *client;

    Com_Printf(
        "num name            version\n"
        "--- --------------- -----------------------------------------\n");

    FOR_EACH_CLIENT(client) {
        Com_Printf("%3i %-15.15s %.52s\n",
                   client->number, client->name,
                   client->version_string ? client->version_string : "-");
    }
}

static void dump_downloads(void)
{
    client_t    *client;
    int         size, percent;
    char        *name;

    Com_Printf(
        "num name            download                                 size    done\n"
        "--- --------------- ---------------------------------------- ------- ----\n");

    FOR_EACH_CLIENT(client) {
        if (client->download) {
            name = client->downloadname;
            size = client->downloadsize;
            if (!size)
                size = 1;
            percent = client->downloadcount * 100 / size;
        } else if (client->http_download) {
            name = "<HTTP download>";
            size = percent = 0;
        } else {
            continue;
        }
        Com_Printf("%3i %-15.15s %-40.40s %-7d %3d%%\n",
                   client->number, client->name, name, size, percent);
    }
}

static void dump_time(void)
{
    client_t    *client;
    char        buffer[MAX_QPATH];
    time_t      clock = time(NULL);
    unsigned    idle;

    Com_Printf(
        "num name            idle time\n"
        "--- --------------- ---- --------\n");

    FOR_EACH_CLIENT(client) {
        idle = (svs.realtime - client->lastactivity) / 1000;
        if (idle > 9999)
            idle = 9999;
        Com_TimeDiff(buffer, sizeof(buffer),
                     &client->connect_time, clock);
        Com_Printf("%3i %-15.15s %4u %s\n",
                   client->number, client->name, idle, buffer);
    }
}

static void dump_lag(void)
{
    client_t    *cl;

    Com_Printf(
        "num name            PLs2c PLc2s Rmin Ravg Rmax dup scale\n"
        "--- --------------- ----- ----- ---- ---- ---- --- -----\n");

    FOR_EACH_CLIENT(cl) {
        Com_Printf("%3i %-15.15s %5.2f %5.2f %4d %4d %4d %3d %5.3f\n",
                   cl->number, cl->name, PL_S2C(cl), PL_C2S(cl),
                   cl->min_ping, AVG_PING(cl), cl->max_ping,
                   cl->numpackets - 1, cl->timescale);
    }
}

static void dump_protocols(void)
{
    client_t    *cl;

    Com_Printf(
        "num name            major minor msglen zlib chan\n"
        "--- --------------- ----- ----- ------ ---- ----\n");

    FOR_EACH_CLIENT(cl) {
        Com_Printf("%3i %-15.15s %5d %5d %6zu  %s  %s\n",
                   cl->number, cl->name, cl->protocol, cl->version,
                   cl->netchan->maxpacketlen,
                   cl->has_zlib ? "yes" : "no ",
                   cl->netchan->type ? "new" : "old");
    }
}

static void dump_settings(void)
{
    client_t    *cl;
    char        opt[8];

    Com_Printf(
        "num name            proto options upd fps\n"
        "--- --------------- ----- ------- --- ---\n");

    opt[6] = ' ';
    opt[7] = 0;
    FOR_EACH_CLIENT(cl) {
        opt[0] = cl->settings[CLS_NOGUN]          ? 'G' : ' ';
        opt[1] = cl->settings[CLS_NOBLEND]        ? 'B' : ' ';
        opt[2] = cl->settings[CLS_RECORDING]      ? 'R' : ' ';
        opt[3] = cl->settings[CLS_NOGIBS]         ? 'I' : ' ';
        opt[4] = cl->settings[CLS_NOFOOTSTEPS]    ? 'F' : ' ';
        opt[5] = cl->settings[CLS_NOPREDICT]      ? 'P' : ' ';
        Com_Printf("%3i %-15.15s %5d %s %3d %3d\n",
                   cl->number, cl->name, cl->protocol, opt,
                   cl->settings[CLS_PLAYERUPDATES], cl->settings[CLS_FPS]);
    }
}

/*
================
SV_Status_f
================
*/
static void SV_Status_f(void)
{
    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }

    if (sv.name[0]) {
        Com_Printf("Current map: %s\n\n", sv.name);
    }

    if (LIST_EMPTY(&sv_clientlist)) {
        Com_Printf("No UDP clients.\n");
    } else {
        if (Cmd_Argc() > 1) {
            char *w = Cmd_Argv(1);
            switch (*w) {
            case 'd': dump_downloads(); break;
            case 'l': dump_lag();       break;
            case 'p': dump_protocols(); break;
            case 's': dump_settings();  break;
            case 't': dump_time();      break;
            case 'v': dump_versions();  break;
            default:
                Com_Printf("Usage: %s [d|l|p|s|t|v]\n", Cmd_Argv(0));
                dump_clients();
                break;
            }
        } else {
            dump_clients();
        }
    }
    Com_Printf("\n");

    SV_MvdStatus_f();
}

/*
==================
SV_ConSay_f
==================
*/
static void SV_ConSay_f(void)
{
    client_t *client;
    char *s;

    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <raw text>\n", Cmd_Argv(0));
        return;
    }

    s = COM_StripQuotes(Cmd_RawArgs());
    FOR_EACH_CLIENT(client) {
        if (client->state != cs_spawned)
            continue;
        SV_ClientPrintf(client, PRINT_CHAT, "console: %s\n", s);
    }

    if (COM_DEDICATED) {
        Com_LPrintf(PRINT_TALK, "console: %s\n", s);
    }
}

/*
==================
SV_Heartbeat_f
==================
*/
static void SV_Heartbeat_f(void)
{
    svs.last_heartbeat = svs.realtime - HEARTBEAT_SECONDS * 1000;
    svs.heartbeat_index = 0;
}

/*
===========
SV_Serverinfo_f

  Examine or change the serverinfo string
===========
*/
static void SV_Serverinfo_f(void)
{
    char serverinfo[MAX_INFO_STRING];

    Cvar_BitInfo(serverinfo, CVAR_SERVERINFO);

    Com_Printf("Server info settings:\n");
    Info_Print(serverinfo);
}

void SV_PrintMiscInfo(void)
{
    char buffer[MAX_QPATH];

    Com_Printf("version              %s\n",
               sv_client->version_string ? sv_client->version_string : "-");
    Com_Printf("protocol (maj/min)   %d/%d\n",
               sv_client->protocol, sv_client->version);
    Com_Printf("maxmsglen            %zu\n", sv_client->netchan->maxpacketlen);
    Com_Printf("zlib support         %s\n", sv_client->has_zlib ? "yes" : "no");
    Com_Printf("netchan type         %s\n", sv_client->netchan->type ? "new" : "old");
    Com_Printf("ping                 %d\n", sv_client->ping);
    Com_Printf("movement fps         %d\n", sv_client->moves_per_sec);
#if USE_FPS
    Com_Printf("update rate          %d\n", sv_client->settings[CLS_FPS]);
#endif
    Com_Printf("RTT (min/avg/max)    %d/%d/%d ms\n",
               sv_client->min_ping, AVG_PING(sv_client), sv_client->max_ping);
    Com_Printf("PL server to client  %.2f%% (approx)\n", PL_S2C(sv_client));
    Com_Printf("PL client to server  %.2f%%\n", PL_C2S(sv_client));
#ifdef USE_PACKETDUP
    Com_Printf("packetdup            %d\n", sv_client->numpackets - 1);
#endif
    Com_Printf("timescale            %.3f\n", sv_client->timescale);
    Com_TimeDiff(buffer, sizeof(buffer),
                 &sv_client->connect_time, time(NULL));
    Com_Printf("connection time      %s\n", buffer);
}

/*
===========
SV_DumpUser_f

Examine all a users info strings
===========
*/
static void SV_DumpUser_f(void)
{
    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }

    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s <userid>\n", Cmd_Argv(0));
        return;
    }

    if (!SV_SetPlayer())
        return;

    Com_Printf("\nuserinfo\n");
    Com_Printf("--------\n");
    Info_Print(sv_client->userinfo);

    Com_Printf("\nmiscinfo\n");
    Com_Printf("--------\n");
    SV_PrintMiscInfo();

    sv_client = NULL;
    sv_player = NULL;
}

/*
==================
SV_Stuff_f

Stuff raw command string to the client.
==================
*/
static void SV_Stuff_f(void)
{
    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }

    if (Cmd_Argc() < 3) {
        Com_Printf("Usage: %s <userid> <raw text>\n", Cmd_Argv(0));
        return;
    }

    if (!SV_SetPlayer())
        return;

    MSG_WriteByte(svc_stufftext);
    MSG_WriteString(COM_StripQuotes(Cmd_RawArgsFrom(2)));
    SV_ClientAddMessage(sv_client, MSG_RELIABLE | MSG_CLEAR);

    sv_client = NULL;
    sv_player = NULL;
}

/*
==================
SV_StuffAll_f

Stuff raw command string to all clients.
==================
*/
static void SV_StuffAll_f(void)
{
    client_t *client;

    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <raw text>\n", Cmd_Argv(0));
        return;
    }

    MSG_WriteByte(svc_stufftext);
    MSG_WriteString(COM_StripQuotes(Cmd_RawArgs()));

    FOR_EACH_CLIENT(client) {
        if (client->state > cs_zombie)
            SV_ClientAddMessage(client, MSG_RELIABLE);
    }

    SZ_Clear(&msg_write);
}

/*
==================
SV_StuffCvar_f

Stuff one or more cvar queries to the client.
==================
*/
static void SV_StuffCvar_f(void)
{
    int i, argc = Cmd_Argc();
    char *c;

    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }

    if (argc < 3) {
        Com_Printf("Usage: %s <userid> <variable> [...]\n", Cmd_Argv(0));
        return;
    }

    if (!SV_SetPlayer())
        return;

    for (i = 2; i < argc; i++) {
        c = Cmd_Argv(i);
        SV_ClientCommand(sv_client, "cmd \177c console %s $%s\n", c, c);
        sv_client->console_queries++;
    }

    sv_client = NULL;
    sv_player = NULL;
}

/*
==================
SV_PrintAll_f

Print raw string to all clients.
==================
*/
static void SV_PrintAll_f(void)
{
    client_t *client;
    char *s;

    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <raw text>\n", Cmd_Argv(0));
        return;
    }

    s = COM_StripQuotes(Cmd_RawArgs());
    FOR_EACH_CLIENT(client) {
        if (client->state > cs_zombie)
            SV_ClientPrintf(client, PRINT_HIGH, "%s\n", s);
    }

    if (COM_DEDICATED) {
        Com_Printf("%s\n", s);
    }
}

static void SV_PickClient_f(void)
{
    char *s;
    netadr_t address;

    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }
    if (sv_maxclients->integer == 1) {
        Com_Printf("Single player server running.\n");
        return;
    }

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <address>\n", Cmd_Argv(0));
        return;
    }

    s = Cmd_Argv(1);
    if (!NET_StringToAdr(s, &address, 0)) {
        Com_Printf("Bad client address: %s\n", s);
        return;
    }
    if (address.port == 0) {
        Com_Printf("Please specify client port explicitly.\n");
        return;
    }

    OOB_PRINT(NS_SERVER, &address, "passive_connect\n");
}

/*
===============
SV_KillServer_f

Kick everyone off, possibly in preparation for a new game
===============
*/
static void SV_KillServer_f(void)
{
    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }

    SV_Shutdown("Server was killed.\n", ERR_DISCONNECT);
}

/*
===============
SV_ServerCommand_f

Let the game dll handle a command
===============
*/
static void SV_ServerCommand_f(void)
{
    if (!ge) {
        Com_Printf("No game loaded.\n");
        return;
    }

    ge->ServerCommand();
}

static void make_mask(netadr_t *mask, netadrtype_t type, int bits)
{
    memset(mask, 0, sizeof(*mask));
    mask->type = type;
    memset(mask->ip.u8, 0xff, bits >> 3);
    if (bits & 7) {
        mask->ip.u8[bits >> 3] = 0xff << (-bits & 7);
    }
}

static bool parse_mask(char *s, netadr_t *addr, netadr_t *mask)
{
    int bits, size;
    char *p;

    p = strchr(s, '/');
    if (p) {
        *p++ = 0;
        if (*p == 0) {
            Com_Printf("Please specify a mask after '/'.\n");
            return false;
        }
        bits = atoi(p);
    } else {
        bits = -1;
    }

    if (!NET_StringToBaseAdr(s, addr)) {
        Com_Printf("Bad address: %s\n", s);
        return false;
    }

    size = addr_bits(addr->type);

    if (bits == -1) {
        bits = size;
    }

    if (bits < 0 || bits > size) {
        Com_Printf("Bad mask: %d bits\n", bits);
        return false;
    }

    make_mask(mask, addr->type, bits);
    return true;
}

static size_t format_mask(addrmatch_t *match, char *buf, size_t buf_size)
{
    int i;
    for (i = 0; i < addr_bits(match->mask.type) && match->mask.ip.u8[i >> 3] & (1 << (7 - (i & 7))); i++)
        ;
    return Q_snprintf(buf, buf_size, "%s/%d", NET_BaseAdrToString(&match->addr), i);
}

void SV_AddMatch_f(list_t *list)
{
    char *s, buf[MAX_QPATH];
    addrmatch_t *match;
    netadr_t addr, mask;
    size_t len;

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <address[/mask]> [comment]\n", Cmd_Argv(0));
        return;
    }

    s = Cmd_Argv(1);
    if (!parse_mask(s, &addr, &mask)) {
        return;
    }

    LIST_FOR_EACH(addrmatch_t, match, list, entry) {
        if (NET_IsEqualBaseAdr(&match->addr, &addr) &&
            NET_IsEqualBaseAdr(&match->mask, &mask)) {
            format_mask(match, buf, sizeof(buf));
            Com_Printf("Entry %s already exists.\n", buf);
            return;
        }
    }

    s = Cmd_ArgsFrom(2);
    len = strlen(s);
    match = Z_Malloc(sizeof(*match) + len);
    match->addr = addr;
    match->mask = mask;
    match->hits = 0;
    match->time = 0;
    memcpy(match->comment, s, len + 1);
    List_Append(list, &match->entry);
}

void SV_DelMatch_f(list_t *list)
{
    char *s;
    addrmatch_t *match, *next;
    netadr_t addr, mask;
    int i;

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <address[/mask]|id|all>\n", Cmd_Argv(0));
        return;
    }

    if (LIST_EMPTY(list)) {
        Com_Printf("Address list is empty.\n");
        return;
    }

    s = Cmd_Argv(1);
    if (!strcmp(s, "all")) {
        LIST_FOR_EACH_SAFE(addrmatch_t, match, next, list, entry) {
            Z_Free(match);
        }
        List_Init(list);
        return;
    }

    // numeric values are just slot numbers
    if (COM_IsUint(s)) {
        i = atoi(s);
        match = LIST_INDEX(addrmatch_t, i - 1, list, entry);
        if (match) {
            goto remove;
        }
        Com_Printf("No such index: %d\n", i);
        return;
    }

    if (!parse_mask(s, &addr, &mask)) {
        return;
    }

    LIST_FOR_EACH(addrmatch_t, match, list, entry) {
        if (NET_IsEqualBaseAdr(&match->addr, &addr) &&
            NET_IsEqualBaseAdr(&match->mask, &mask)) {
remove:
            List_Remove(&match->entry);
            Z_Free(match);
            return;
        }
    }
    Com_Printf("No such entry: %s\n", s);
}

void SV_ListMatches_f(list_t *list)
{
    addrmatch_t *match;
    char last[MAX_QPATH];
    char addr[MAX_QPATH];
    int id = 0;

    if (LIST_EMPTY(list)) {
        Com_Printf("Address list is empty.\n");
        return;
    }

    Com_Printf("id address/mask       hits last hit     comment\n"
               "-- ------------------ ---- ------------ -------\n");
    LIST_FOR_EACH(addrmatch_t, match, list, entry) {
        format_mask(match, addr, sizeof(addr));
        if (!match->time) {
            strcpy(last, "never");
        } else {
            struct tm *tm = localtime(&match->time);
            if (!tm || !strftime(last, sizeof(last), "%d %b %H:%M", tm))
                strcpy(last, "error");
        }
        Com_Printf("%-2d %-18s %-4u %-12s %s\n", ++id, addr,
                   match->hits, last, match->comment);
    }
}

static void SV_AddBan_f(void)
{
    SV_AddMatch_f(&sv_banlist);
}
static void SV_DelBan_f(void)
{
    SV_DelMatch_f(&sv_banlist);
}
static void SV_ListBans_f(void)
{
    SV_ListMatches_f(&sv_banlist);
}

static void SV_AddBlackHole_f(void)
{
    SV_AddMatch_f(&sv_blacklist);
}
static void SV_DelBlackHole_f(void)
{
    SV_DelMatch_f(&sv_blacklist);
}
static void SV_ListBlackHoles_f(void)
{
    SV_ListMatches_f(&sv_blacklist);
}

static void SV_AddStuffCmd(list_t *list, int arg, const char *what)
{
    char *s;
    stuffcmd_t *stuff;
    size_t len;

    if (!list) {
        return;
    }

    s = COM_StripQuotes(Cmd_RawArgsFrom(arg));
    LIST_FOR_EACH(stuffcmd_t, stuff, list, entry) {
        if (!strcmp(stuff->string, s)) {
            Com_Printf("%scmd already exists: %s\n", what, s);
            return;
        }
    }

    len = strlen(s);
    stuff = Z_Malloc(sizeof(*stuff) + len);
    memcpy(stuff->string, s, len + 1);
    List_Append(list, &stuff->entry);
}

static void SV_DelStuffCmd(list_t *list, int arg, const char *what)
{
    char *s;
    stuffcmd_t *stuff, *next;
    int i;

    if (!list) {
        return;
    }
    if (LIST_EMPTY(list)) {
        Com_Printf("No %scmds registered.\n", what);
        return;
    }

    s = COM_StripQuotes(Cmd_RawArgsFrom(arg));
    if (!strcmp(s, "all")) {
        LIST_FOR_EACH_SAFE(stuffcmd_t, stuff, next, list, entry) {
            Z_Free(stuff);
        }
        List_Init(list);
        return;
    }

    if (COM_IsUint(s)) {
        i = atoi(s);
        stuff = LIST_INDEX(stuffcmd_t, i - 1, list, entry);
        if (!stuff) {
            Com_Printf("No such %scmd index: %d\n", what, i);
            return;
        }
    } else {
        LIST_FOR_EACH(stuffcmd_t, stuff, list, entry) {
            if (!strcmp(stuff->string, s)) {
                goto remove;
            }
        }
        Com_Printf("No such %scmd string: %s\n", what, s);
        return;
    }

remove:
    List_Remove(&stuff->entry);
    Z_Free(stuff);
}

static void SV_ListStuffCmds(list_t *list, const char *what)
{
    stuffcmd_t *stuff;
    int id = 0;

    if (!list) {
        return;
    }
    if (LIST_EMPTY(list)) {
        Com_Printf("No %scmds registered.\n", what);
        return;
    }

    Com_Printf("id command\n"
               "-- -------\n");
    LIST_FOR_EACH(stuffcmd_t, stuff, list, entry) {
        Com_Printf("%-2d %s\n", ++id, stuff->string);
    }
}

static list_t *SV_FindStuffList(void)
{
    char *s = Cmd_Argv(1);

    if (!strcmp(s, "connect")) {
        return &sv_cmdlist_connect;
    }
    if (!strcmp(s, "begin")) {
        return &sv_cmdlist_begin;
    }

    Com_Printf("Unknown stuffcmd list: %s\n", s);
    return NULL;
}

static void SV_AddStuffCmd_f(void)
{
    if (Cmd_Argc() < 3) {
        Com_Printf("Usage: %s <list> <command>\n", Cmd_Argv(0));
        return;
    }

    SV_AddStuffCmd(SV_FindStuffList(), 2, "Stuff");
}

static void SV_DelStuffCmd_f(void)
{
    if (Cmd_Argc() < 3) {
        Com_Printf("Usage: %s <list> <id|cmd|all>\n", Cmd_Argv(0));
        return;
    }

    SV_DelStuffCmd(SV_FindStuffList(), 2, "stuff");
}

static void SV_ListStuffCmds_f(void)
{
    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s <list>\n", Cmd_Argv(0));
        return;
    }

    SV_ListStuffCmds(SV_FindStuffList(), "stuff");
}

static void SV_StuffCmd_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        Prompt_AddMatch(ctx, "connect");
        Prompt_AddMatch(ctx, "begin");
    }
}

static void SV_AddLrconCmd_f(void)
{
    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <command>\n", Cmd_Argv(0));
        return;
    }

    SV_AddStuffCmd(&sv_lrconlist, 1, "Lrcon");
}

static void SV_DelLrconCmd_f(void)
{
    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <id|cmd|all>\n", Cmd_Argv(0));
        return;
    }

    SV_DelStuffCmd(&sv_lrconlist, 1, "lrcon");
}

static void SV_ListLrconCmds_f(void)
{
    SV_ListStuffCmds(&sv_lrconlist, "lrcon");
}

static const char *const filteractions[FA_MAX] = {
    "ignore", "log", "print", "stuff", "kick"
};

static void SV_AddFilterCmd_f(void)
{
    char *s, *comment = NULL;
    filtercmd_t *filter;
    filteraction_t action = FA_IGNORE;
    size_t len;

    if (Cmd_Argc() < 2) {
usage:
        Com_Printf("Usage: %s <command> [ignore|log|print|stuff|kick] [comment]\n", Cmd_Argv(0));
        return;
    }

    if (Cmd_Argc() > 2) {
        s = Cmd_Argv(2);
        if (!Q_stricmp(s, "ignore"))
            action = FA_IGNORE;
        else if (!Q_stricmp(s, "log"))
            action = FA_LOG;
        else if (!Q_stricmp(s, "print") || !Q_stricmp(s, "message"))
            action = FA_PRINT;
        else if (!Q_stricmp(s, "stuff"))
            action = FA_STUFF;
        else if (!Q_stricmp(s, "kick"))
            action = FA_KICK;
        else
            goto usage;
    }

    s = Cmd_Argv(1);
    LIST_FOR_EACH(filtercmd_t, filter, &sv_filterlist, entry) {
        if (!Q_stricmp(filter->string, s)) {
            Com_Printf("Filtercmd already exists: %s\n", s);
            return;
        }
    }

    if (action >= FA_PRINT && Cmd_Argc() > 3)
        comment = Z_CopyString(Cmd_ArgsFrom(3));

    len = strlen(s);
    filter = Z_Malloc(sizeof(*filter) + len);
    memcpy(filter->string, s, len + 1);
    filter->action = action;
    filter->comment = comment;
    List_Append(&sv_filterlist, &filter->entry);
}

static void SV_DelFilterCmd_f(void)
{
    filtercmd_t *filter, *next;
    char *s;
    int i;

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <id|cmd|all>\n", Cmd_Argv(0));
        return;
    }

    if (LIST_EMPTY(&sv_filterlist)) {
        Com_Printf("No filtercmds registered.\n");
        return;
    }

    s = Cmd_Argv(1);
    if (!strcmp(s, "all")) {
        LIST_FOR_EACH_SAFE(filtercmd_t, filter, next, &sv_filterlist, entry) {
            Z_Free(filter->comment);
            Z_Free(filter);
        }
        List_Init(&sv_filterlist);
        return;
    }

    if (COM_IsUint(s)) {
        i = atoi(s);
        filter = LIST_INDEX(filtercmd_t, i - 1, &sv_filterlist, entry);
        if (!filter) {
            Com_Printf("No such filtercmd index: %d\n", i);
            return;
        }
    } else {
        LIST_FOR_EACH(filtercmd_t, filter, &sv_filterlist, entry) {
            if (!Q_stricmp(filter->string, s)) {
                goto remove;
            }
        }
        Com_Printf("No such filtercmd string: %s\n", s);
        return;
    }

remove:
    List_Remove(&filter->entry);
    Z_Free(filter->comment);
    Z_Free(filter);
}

static void SV_ListFilterCmds_f(void)
{
    filtercmd_t *filter;
    int id = 0;

    if (LIST_EMPTY(&sv_filterlist)) {
        Com_Printf("No filtercmds registered.\n");
        return;
    }

    Com_Printf("id command          action comment\n"
               "-- ---------------- ------ -------\n");
    LIST_FOR_EACH(filtercmd_t, filter, &sv_filterlist, entry) {
        Com_Printf("%-2d %-16s %-6s %s\n", ++id,
                   filter->string, filteractions[filter->action],
                   filter->comment ? filter->comment : "");
    }
}

static void SV_AddCvarBan(list_t *list, const char *what)
{
    char *s, *comment = NULL;
    cvarban_t *ban;
    filteraction_t action = FA_LOG;

    if (Cmd_Argc() < 3) {
usage:
        Com_Printf("Usage: %s <cvar> <match> [log|print|stuff|kick] [comment]\n", Cmd_Argv(0));
        return;
    }

    if (Cmd_Argc() > 3) {
        s = Cmd_Argv(3);
        if (!Q_stricmp(s, "log"))
            action = FA_LOG;
        else if (!Q_stricmp(s, "print") || !Q_stricmp(s, "message"))
            action = FA_PRINT;
        else if (!Q_stricmp(s, "stuff"))
            action = FA_STUFF;
        else if (!Q_stricmp(s, "kick"))
            action = FA_KICK;
        else
            goto usage;
    }

    LIST_FOR_EACH(cvarban_t, ban, list, entry) {
        if (!Q_stricmp(ban->var, Cmd_Argv(1)) &&
            !Q_stricmp(ban->match, Cmd_Argv(2)) &&
            ban->action == action) {
            Com_Printf("%sban already exists: %s\n", what, Cmd_ArgsRange(1, 3));
            return;
        }
    }

    if (action >= FA_PRINT && Cmd_Argc() > 4)
        comment = Z_CopyString(Cmd_ArgsFrom(4));

    ban = Z_Malloc(sizeof(*ban));
    ban->action = action;
    ban->var = Z_CopyString(Cmd_Argv(1));
    ban->match = Z_CopyString(Cmd_Argv(2));
    ban->comment = comment;
    List_Append(list, &ban->entry);
}

static void SV_FreeCvarBan(cvarban_t *ban)
{
    Z_Free(ban->comment);
    Z_Free(ban->match);
    Z_Free(ban->var);
    Z_Free(ban);
}

static void SV_DelCvarBan(list_t *list, const char *what)
{
    cvarban_t *ban, *next;
    char *s;
    int i, count = 0;

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <id|var|all>\n", Cmd_Argv(0));
        return;
    }

    if (LIST_EMPTY(list)) {
        Com_Printf("No %sbans registered.\n", what);
        return;
    }

    s = Cmd_Argv(1);
    if (!strcmp(s, "all")) {
        LIST_FOR_EACH_SAFE(cvarban_t, ban, next, list, entry) {
            SV_FreeCvarBan(ban);
            count++;
        }
        List_Init(list);
        goto done;
    }

    if (COM_IsUint(s)) {
        i = atoi(s);
        ban = LIST_INDEX(cvarban_t, i - 1, list, entry);
        if (!ban) {
            Com_Printf("No such %sban index: %d\n", what, i);
            return;
        }
        List_Remove(&ban->entry);
        SV_FreeCvarBan(ban);
        return;
    }

    LIST_FOR_EACH_SAFE(cvarban_t, ban, next, list, entry) {
        if (!Q_stricmp(ban->var, s)) {
            List_Remove(&ban->entry);
            SV_FreeCvarBan(ban);
            count++;
        }
    }

    if (!count) {
        Com_Printf("No such %sban string: %s\n", what, s);
        return;
    }

done:
    Com_Printf("Removed %d %sban%s.\n", count, what, count == 1 ? "" : "s");
}

static void SV_ListCvarBans(list_t *list, const char *what)
{
    cvarban_t *ban;
    int id = 0;

    if (LIST_EMPTY(list)) {
        Com_Printf("No %sbans registered.\n", what);
        return;
    }

    Com_Printf("id var              match            action comment\n"
               "-- ---------------- ---------------- ------ -------\n");
    LIST_FOR_EACH(cvarban_t, ban, list, entry) {
        Com_Printf("%-2d %-16s %-16s %-6s %s\n", ++id,
                   ban->var, ban->match, filteractions[ban->action],
                   ban->comment ? ban->comment : "");
    }
}

static void SV_CheckCvarBans_f(void)
{
    client_t *client;
    cvarban_t *ban;

    if (!svs.initialized) {
        Com_Printf("No server running.\n");
        return;
    }

    if (LIST_EMPTY(&sv_cvarbanlist)) {
        Com_Printf("No cvarbans registered.\n");
        return;
    }

    FOR_EACH_CLIENT(client)
        if (client->state == cs_spawned)
            LIST_FOR_EACH(cvarban_t, ban, &sv_cvarbanlist, entry)
                SV_ClientCommand(client, "cmd \177c %s $%s\n", ban->var, ban->var);
}

static void SV_AddCvarBan_f(void)
{
    SV_AddCvarBan(&sv_cvarbanlist, "Cvar");
}
static void SV_DelCvarBan_f(void)
{
    SV_DelCvarBan(&sv_cvarbanlist, "cvar");
}
static void SV_ListCvarBans_f(void)
{
    SV_ListCvarBans(&sv_cvarbanlist, "cvar");
}

static void SV_AddInfoBan_f(void)
{
    SV_AddCvarBan(&sv_infobanlist, "Userinfo");
}
static void SV_DelInfoBan_f(void)
{
    SV_DelCvarBan(&sv_infobanlist, "userinfo");
}
static void SV_ListInfoBans_f(void)
{
    SV_ListCvarBans(&sv_infobanlist, "userinfo");
}

#if USE_MVD_CLIENT || USE_MVD_SERVER

const cmd_option_t o_record[] = {
    { "h", "help", "display this message" },
    { "z", "compress", "compress file with gzip" },
    { NULL }
};

static void SV_Record_c(genctx_t *ctx, int argnum)
{
#if USE_MVD_CLIENT
    // TODO
    if (argnum == 1) {
        MVD_File_g(ctx);
    }
#endif
}

static void SV_Record_f(void)
{
#if USE_MVD_CLIENT
    if (sv.state == ss_broadcast) {
        MVD_StreamedRecord_f();
        return;
    }
#endif

    SV_MvdRecord_f();
}

static void SV_Stop_f(void)
{
#if USE_MVD_CLIENT
    if (sv.state == ss_broadcast) {
        MVD_StreamedStop_f();
        return;
    }
#endif

    SV_MvdStop_f();
}

#endif

//===========================================================

static const cmdreg_t c_server[] = {
    { "heartbeat", SV_Heartbeat_f },
    { "kick", SV_Kick_f, SV_SetPlayer_c },
    { "kickban", SV_Kick_f, SV_SetPlayer_c },
    { "status", SV_Status_f },
    { "serverinfo", SV_Serverinfo_f },
    { "dumpuser", SV_DumpUser_f, SV_SetPlayer_c },
    { "stuff", SV_Stuff_f, SV_SetPlayer_c },
    { "stuffall", SV_StuffAll_f },
    { "stuffcvar", SV_StuffCvar_f, SV_SetPlayer_c },
    { "printall", SV_PrintAll_f },
    { "map", SV_Map_f, SV_Map_c },
    { "q1demo", SV_Q1Demo_f },
    { "q3demo", SV_Q3Demo_f },
    { "demomap", SV_DemoMap_f },
    { "gamemap", SV_GameMap_f, SV_Map_c },
    { "dumpents", SV_DumpEnts_f },
    { "setmaster", SV_SetMaster_f },
    { "listmasters", SV_ListMasters_f },
    { "killserver", SV_KillServer_f },
    { "sv", SV_ServerCommand_f },
    { "pickclient", SV_PickClient_f },
    { "addban", SV_AddBan_f },
    { "delban", SV_DelBan_f },
    { "listbans", SV_ListBans_f },
    { "addblackhole", SV_AddBlackHole_f },
    { "delblackhole", SV_DelBlackHole_f },
    { "listblackholes", SV_ListBlackHoles_f },
    { "addstuffcmd", SV_AddStuffCmd_f, SV_StuffCmd_c },
    { "delstuffcmd", SV_DelStuffCmd_f, SV_StuffCmd_c },
    { "liststuffcmds", SV_ListStuffCmds_f, SV_StuffCmd_c },
    { "addlrconcmd", SV_AddLrconCmd_f },
    { "dellrconcmd", SV_DelLrconCmd_f },
    { "listlrconcmds", SV_ListLrconCmds_f },
    { "addfiltercmd", SV_AddFilterCmd_f },
    { "delfiltercmd", SV_DelFilterCmd_f },
    { "listfiltercmds", SV_ListFilterCmds_f },
    { "checkcvarbans", SV_CheckCvarBans_f },
    { "addcvarban", SV_AddCvarBan_f },
    { "delcvarban", SV_DelCvarBan_f },
    { "listcvarbans", SV_ListCvarBans_f },
    { "adduserinfoban", SV_AddInfoBan_f },
    { "deluserinfoban", SV_DelInfoBan_f },
    { "listuserinfobans", SV_ListInfoBans_f },
#if USE_MVD_CLIENT || USE_MVD_SERVER
    { "mvdrecord", SV_Record_f, SV_Record_c },
    { "mvdstop", SV_Stop_f },
#endif

    { NULL }
};


/*
==================
SV_InitOperatorCommands
==================
*/
void SV_InitOperatorCommands(void)
{
    Cmd_Register(c_server);

    if (COM_DEDICATED)
        Cmd_AddCommand("say", SV_ConSay_f);
}

