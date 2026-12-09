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
*/

/*
QUAKE III SERVERS, JOINED (Matt, 2026-12-08: "Okay I see the list, lets make
joining work"). "q3connect <address>" - and Enter on a Quake III server in
the server browser - joins a Quake III Arena server as a player of it.

The connection is common/q3client.c's (ioquake3's client protocol: the
handshake, the netchan, the pure check, the usercmds), on the client's own
socket: its packets are taken here before the client sees them
(CL_Q3Live_Packet). Once its gamestate has come, its map is started here as
a local game in the Quake III demo player's live mode (server/commands.c
SV_PlayQ3Live, baseq2 g_q3demo.c LIVE): the game reads the server's
messages from here as it reads a demo's (Q3Live_ReadMessage), draws the
world they describe, and our player's moves and commands come back through
it (Q3Live_SendCmd, Q3Live_Command) to go out in the packets sent here, at
most one every 16 ms (cl_maxpackets 60), one at least every 50 ms.

A new gamestate (the server changed maps) starts its map again. Leaving -
disconnect, quit, another game - says goodbye to the server; the server
dropping us leaves the local game, and says why.
*/

#include "client.h"
#include "shared/game.h"     // q3live_cmd_t: the game's move
#include "common/q3client.h"
#include "common/q3shader.h"
#include "q3player.h"
#include "q3predict.h"

static struct {
    bool            active;         // a connection, in any state but closed
    q3client_t      c;
    netadr_t        address;
    char            name[MAX_QPATH];
    q3c_state_t     last_state;
    int             gamestate;      // the gamestate's message number the map was started for
    char            map[MAX_QPATH];
    bool            map_started;
    bool            cmd_pending;    // a move since the last packet
    int             last_cmd_time;  // the last move's server time

    // MAPS FROM THE SERVER: the paks still to come, the one coming
    struct {
        char        remote[MAX_QPATH];  // "baseq3/map_x.pk3"
        char        name[MAX_QPATH];    // "map_x"
        int         checksum;           // sv_referencedPaks': what it must be
    } downloads[16];
    int             num_downloads, next_download;
    bool            downloading;
    int             download_printed, donedl_time, download_start;
    http_fetch_t    *http;          // from the server's sv_dlURL, when it has one
} q3l;

/*
OUR MOVE, PREDICTED (Matt, 2026-12-08: "Lag was rough ... Need the
prediction for sure"). Quake III's client moves its own player every frame:
from the newest snapshot's player state, each move the server hasn't run
yet, with the server's own movement code (q3predict.c, cgame cg_predict.c).
What the server then puts right fades out over 100 ms (cg_errorDecay)
rather than jumping; a step up is eased in over 200 ms (cg.stepChange).
*/
#define Q3PRED_ERROR_DECAY  100
#define Q3PRED_STEP_TIME    200
#define Q3PRED_MAX_ERROR    64      // more: a jump of the server's, not an error
#define Q3PM_FOLLOW         4096    // PMF_FOLLOW: watching someone else
#define Q3EF_TELEPORT_BIT   4

static struct {
    bool            valid;
    int             snap_count;     // the snapshot the last one started from
    int             last_cmd;       // the newest move it ran
    vec3_t          last_origin;    // where that left us
    vec3_t          error;          // the server's last correction, fading
    int             error_time;
    float           step;           // a step up, eased in
    int             step_time;
    int             teleport;       // the snapshot's teleport bit
    int             last_fire_cmd;  // the newest move whose shot was shown
} q3pred;

static void q3l_send(void *ctx, const unsigned char *data, int len)
{
    NET_SendPacket(NS_CLIENT, data, len, &q3l.address);
}

// no backslashes, quotes or semicolons in a userinfo value
static void q3l_clean(char *s)
{
    for (; *s; s++)
        if (*s == '\\' || *s == '"' || *s == ';')
            *s = '_';
}

// our userinfo for Quake III: the player's name, a Quake III model when the
// player setup has one (players/<model>/ with Quake III's parts), else Sarge
static void q3l_userinfo(char *out, size_t size)
{
    char name[MAX_CLIENT_NAME], model[MAX_QPATH], *slash;
    const char *gender = Cvar_VariableString("gender");
    const char *sex = !Q_stricmp(gender, "female") ? "female" : !Q_stricmp(gender, "male") ? "male" : "none";

    Q_strlcpy(name, Cvar_VariableString("name"), sizeof(name));
    q3l_clean(name);
    if (!name[0])
        Q_strlcpy(name, "Player", sizeof(name));

    Q_strlcpy(model, Cvar_VariableString("skin"), sizeof(model));
    slash = strchr(model, '/');
    if (slash)
        *slash = 0;
    if (!model[0] || !Q3P_ModelExists(model)) {
        Q_strlcpy(model, "sarge", sizeof(model));
        sex = "male";
    } else if (slash && slash[1] && Q_stricmp(slash + 1, "default")) {
        *slash = '/';   // a skin of it: "sarge/red"
    }
    q3l_clean(model);

    Q_snprintf(out, size, "\\name\\%s\\rate\\25000\\snaps\\20\\model\\%s\\headmodel\\%s"
               "\\handicap\\100\\color1\\4\\color2\\5\\sex\\%s\\cl_anonymous\\0\\teamtask\\0"
               "\\cg_predictItems\\1", name, model, model, sex);
}

static void q3l_close(void)
{
    HTTP_FetchFree(q3l.http);
    q3l.http = NULL;
    q3l.downloading = false;
    q3l.donedl_time = 0;
    Q3C_Free(&q3l.c);
    q3l.active = false;
    q3l.map_started = false;
    q3l.gamestate = -1;
}

/*
The "cp" a pure server wants: our baseq3 paks' checksums, from each one's
zip directory - the last few megabytes of the file. 1 sent, 0 not pure,
-1 pure and its cgame isn't in our paks (a mod's).
*/
static int q3l_pure(void)
{
    static q3c_pak_t paks[Q3C_MAX_PAKS];
    int count = 0, i, result;

    for (i = 0; i < 10 && count < Q3C_MAX_PAKS; i++) {
        char path[MAX_OSPATH];
        FILE *f;
        long size, want;
        byte *buf;

        Q_snprintf(path, sizeof(path), "%s/baseq3/pak%d.pk3", Cvar_VariableString("basedir"), i);
        f = fopen(path, "rb");
        if (!f)
            continue;
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        want = min(size, 8L * 1024 * 1024);
        buf = Z_Malloc(want);
        if (fseek(f, size - want, SEEK_SET) == 0 && fread(buf, 1, want, f) == (size_t)want &&
            Q3C_PakInfo(buf, (int)want, &paks[count]))
            count++;
        Z_Free(buf);
        fclose(f);
    }
    // and the ones downloaded (MAPS FROM THE SERVER)
    {
        char dir[MAX_OSPATH];
        listfiles_t list;

        Q_snprintf(dir, sizeof(dir), "%s/baseq3/downloads", Cvar_VariableString("basedir"));
        memset(&list, 0, sizeof(list));
        list.filter = ".pk3";
        Sys_ListFiles_r(&list, dir, 0);
        for (i = 0; i < list.count; i++) {
            char path[MAX_OSPATH];
            FILE *f;
            long size, want;
            byte *buf;

            Q_snprintf(path, sizeof(path), "%s/%s", dir, list.files[i]);
            Z_Free(list.files[i]);
            if (count >= Q3C_MAX_PAKS || !(f = fopen(path, "rb")))
                continue;
            fseek(f, 0, SEEK_END);
            size = ftell(f);
            want = min(size, 8L * 1024 * 1024);
            buf = Z_Malloc(want);
            if (fseek(f, size - want, SEEK_SET) == 0 && fread(buf, 1, want, f) == (size_t)want &&
                Q3C_PakInfo(buf, (int)want, &paks[count]))
                count++;
            Z_Free(buf);
            fclose(f);
        }
        Z_Free(list.files);
    }
    result = Q3C_PurePaks(&q3l.c, paks, count);
    for (i = 0; i < count; i++)
        Q3C_FreePak(&paks[i]);
    return result;
}

bool CL_Q3Live_Active(void)
{
    return q3l.active;
}

// a packet from the Quake III server: ours, not the client's
bool CL_Q3Live_Packet(void)
{
    if (!q3l.active || !NET_IsEqualAdr(&net_from, &q3l.address))
        return false;
    Q3C_Packet(&q3l.c, msg_read.data, msg_read.cursize, Sys_Milliseconds());
    return true;
}

void CL_Q3Live_Disconnect(void)
{
    if (!q3l.active)
        return;
    Q3C_Disconnect(&q3l.c);
    Com_Printf("Left the Quake III server %s.\n", q3l.name);
    q3l_close();
}

/*
MAPS FROM THE SERVER (Matt, 2026-12-08: "yeah"). A server on a map that isn't
here sends it: its systeminfo names the paks its game uses
(sv_referencedPakNames, their checksums sv_referencedPaks); each baseq3 one
that isn't in baseq3/ or baseq3/downloads/ is asked for ("download"), comes
over the connection a block at a time (common/q3client.c), has its checksum
checked against the server's, and goes in baseq3/downloads/ - on the path at
once (files.c FS_AddDownloadedPak) for its maps, textures and models, never
its scripts. Then "donedl", and the server's gamestate again: the map.
A server with a web address for its files (sv_dlURL) sends them from there,
over HTTP (client/http.c HTTP_Fetch*); over the connection if that fails.
Only baseq3 paks are fetched: a mod folder's (osp/...) are its code.
cl_q3_allow_download 0: none (the server can't be joined then).
*/
static cvar_t *cl_q3_allow_download;

static bool q3l_have_pak(const char *name)
{
    char path[MAX_OSPATH];
    FILE *f;

    Q_snprintf(path, sizeof(path), "%s/baseq3/%s.pk3", Cvar_VariableString("basedir"), name);
    if ((f = fopen(path, "rb")) != NULL) {
        fclose(f);
        return true;
    }
    Q_snprintf(path, sizeof(path), "%s/baseq3/downloads/%s.pk3", Cvar_VariableString("basedir"), name);
    if ((f = fopen(path, "rb")) != NULL) {
        fclose(f);
        return true;
    }
    return false;
}

// a pak's name as the server gives it: baseq3/, then letters, digits, - _ .
static bool q3l_pak_name(const char *full, char *name, size_t size)
{
    const char *p;

    if (Q_strncasecmp(full, "baseq3/", 7))
        return false;
    for (p = full + 7; *p; p++)
        if (!Q_isalnum(*p) && *p != '_' && *p != '-' && *p != '.')
            return false;
    if (!full[7] || strstr(full, "..") || strlen(full + 7) >= size)
        return false;
    Q_strlcpy(name, full + 7, size);
    return true;
}

// what the server's game uses that isn't here: the count queued
static int q3l_queue_downloads(void)
{
    char names[Q3C_MAX_STRING * 8], sums[Q3C_MAX_STRING * 8];
    const char *sys = Q3C_ConfigString(&q3l.c, 1), *n = names, *s = sums;

    Q3C_InfoValue(sys, "sv_referencedPakNames", names, sizeof(names));
    Q3C_InfoValue(sys, "sv_referencedPaks", sums, sizeof(sums));
    q3l.num_downloads = q3l.next_download = 0;
    for (;;) {
        char full[MAX_QPATH], name[MAX_QPATH], *token;
        int checksum;

        token = COM_Parse(&n);
        if (!token[0])
            break;
        Q_strlcpy(full, token, sizeof(full));
        checksum = atoi(COM_Parse(&s));
        if (!q3l_pak_name(full, name, sizeof(name)) || q3l_have_pak(name))
            continue;
        if (q3l.num_downloads == q_countof(q3l.downloads))
            break;
        Q_snprintf(q3l.downloads[q3l.num_downloads].remote, sizeof(q3l.downloads[0].remote), "%s.pk3", full);
        Q_strlcpy(q3l.downloads[q3l.num_downloads].name, name, sizeof(q3l.downloads[0].name));
        q3l.downloads[q3l.num_downloads].checksum = checksum;
        q3l.num_downloads++;
    }
    return q3l.num_downloads;
}

// over the connection (common/q3client.c), unless the server allows only
// its web address (sv_allowDownload 4)
static void q3l_udp_download(void)
{
    char allow[16];

    Q3C_InfoValue(Q3C_ConfigString(&q3l.c, 0), "sv_allowDownload", allow, sizeof(allow));
    if (atoi(allow) & 4) {
        Com_Printf("Quake III: server %s sends its files only from its web address.\n", q3l.name);
        CL_Q3Live_Disconnect();
        return;
    }
    q3l.download_start = Sys_Milliseconds();
    Q3C_BeginDownload(&q3l.c, q3l.downloads[q3l.next_download].remote);
}

static void q3l_next_download(void)
{
    if (q3l.next_download >= q3l.num_downloads) {
        // all here: the server sends its gamestate again, and the map starts
        q3l.downloading = false;
        Q3C_AddCommand(&q3l.c, "donedl");
        q3l.donedl_time = Sys_Milliseconds();
        Com_Printf("Quake III: downloads done.\n");
        return;
    }
    q3l.downloading = true;
    q3l.download_printed = 0;
    q3l.download_start = Sys_Milliseconds();
    Com_Printf("Quake III: downloading %s (%d of %d)...\n", q3l.downloads[q3l.next_download].remote,
               q3l.next_download + 1, q3l.num_downloads);

    // the server's web address for its files (ioq3 sv_dlURL), unless it
    // says not to (sv_allowDownload 2): many times faster than over the
    // connection, which a server sends at one 1 KB block per message
    {
        char url[MAX_OSPATH], allow[16];
        const char *info = Q3C_ConfigString(&q3l.c, 0);

        Q3C_InfoValue(info, "sv_dlURL", url, sizeof(url));
        Q3C_InfoValue(info, "sv_allowDownload", allow, sizeof(allow));
        if (!(atoi(allow) & 2) && (!Q_strncasecmp(url, "http://", 7) || !Q_strncasecmp(url, "https://", 8))) {
            size_t len = strlen(url);
            while (len && url[len - 1] == '/')
                url[--len] = 0;
            Q_strlcat(url, "/", sizeof(url));
            if (Q_strlcat(url, q3l.downloads[q3l.next_download].remote, sizeof(url)) < sizeof(url) &&
                (q3l.http = HTTP_FetchStart(url, Q3C_MAX_DOWNLOAD)) != NULL) {
                Com_Printf("Quake III: from %s\n", url);
                return;
            }
        }
    }
    q3l_udp_download();
}

// a whole one: checked, kept, on the path; false: no good
static bool q3l_finish_download(const unsigned char *data, int size)
{
    const int at = q3l.next_download;
    char path[MAX_OSPATH];
    q3c_pak_t pak;
    FILE *f;
    bool ok;

    if (!data || !Q3C_PakInfo(data, size, &pak)) {
        Com_Printf("Quake III: %s isn't a pak.\n", q3l.downloads[at].remote);
        return false;
    }
    ok = !q3l.downloads[at].checksum || pak.checksum == q3l.downloads[at].checksum;
    Q3C_FreePak(&pak);
    if (!ok) {
        Com_Printf("Quake III: %s isn't the server's (its checksum is wrong).\n", q3l.downloads[at].remote);
        return false;
    }
    Q_snprintf(path, sizeof(path), "%s/baseq3/downloads/%s.pk3", Cvar_VariableString("basedir"), q3l.downloads[at].name);
    for (char *p = path; *p; p++)
        if (*p == '\\')
            *p = '/';   // FS_CreatePath's separators
    FS_CreatePath(path);
    f = fopen(path, "wb");
    if (!f || fwrite(data, 1, size, f) != (size_t)size) {
        if (f)
            fclose(f);
        Com_Printf("Quake III: couldn't write %s.\n", path);
        return false;
    }
    fclose(f);
    Com_Printf("Quake III: %s downloaded (%d KB in %d s).\n", q3l.downloads[at].name, size >> 10,
               (Sys_Milliseconds() - q3l.download_start) / 1000);
    if (!FS_AddDownloadedPak(path))
        return false;
    Q3Shader_AddNewScripts();   // its map's shaders, never in place of a stock one
    return true;
}

// how far it has come, a second at a time
static void q3l_download_progress(int have, int total)
{
    const int now = Sys_Milliseconds(), secs = (now - q3l.download_start) / 1000;
    int rate;

    if (now - q3l.download_printed < 1000 || total <= 0)
        return;
    q3l.download_printed = now;
    rate = secs > 0 ? have / secs : 0;
    Com_Printf("Quake III: %s %d%% of %d KB, %d KB/s", q3l.downloads[q3l.next_download].name,
               (int)((int64_t)have * 100 / total), total >> 10, rate >> 10);
    if (rate > 0)
        Com_Printf(", %d:%02d left", (total - have) / rate / 60, (total - have) / rate % 60);
    Com_Printf(" (\"disconnect\" to stop)\n");
}

static void q3l_download_frame(void)
{
    if (q3l.http) {
        size_t have, total;
        const int result = HTTP_FetchRun(q3l.http, &have, &total);

        if (result == 0) {
            q3l_download_progress((int)have, (int)total);
            return;
        }
        if (result > 0) {
            size_t size;
            const unsigned char *data = HTTP_FetchData(q3l.http, &size);
            const bool ok = q3l_finish_download(data, (int)size);
            HTTP_FetchFree(q3l.http);
            q3l.http = NULL;
            if (!ok) {
                CL_Q3Live_Disconnect();
                return;
            }
            q3l.next_download++;
            q3l_next_download();
            return;
        }
        // the web address failed: over the connection, then
        Com_Printf("Quake III: the server's web address failed (%s); over the connection instead.\n",
                   HTTP_FetchError(q3l.http));
        HTTP_FetchFree(q3l.http);
        q3l.http = NULL;
        q3l_udp_download();
        return;
    }

    if (q3l.c.dl_error[0]) {
        Com_Printf("Quake III: can't download %s: %s\n", q3l.downloads[q3l.next_download].remote, q3l.c.dl_error);
        Q3C_EndDownload(&q3l.c);
        CL_Q3Live_Disconnect();
        return;
    }
    if (q3l.c.dl_done) {
        if (!q3l_finish_download(q3l.c.dl_data, q3l.c.dl_count)) {
            Q3C_EndDownload(&q3l.c);
            CL_Q3Live_Disconnect();
            return;
        }
        Q3C_EndDownload(&q3l.c);
        q3l.next_download++;
        q3l_next_download();
        return;
    }
    q3l_download_progress(q3l.c.dl_count, q3l.c.dl_size);
}

static const char *const q3l_state_text[] = {
    "", "asking %s to join", "joining %s", "joined %s, waiting for its game", "%s: loading its map", "in the game on %s"
};

void CL_Q3Live_Frame(void)
{
    const int now = Sys_Milliseconds();
    q3c_state_t state;

    if (!q3l.active)
        return;

    Q3C_Frame(&q3l.c, now);
    state = q3l.c.state;
    if (state != q3l.last_state) {
        q3l.last_state = state;
        if (state > Q3C_DISCONNECTED && state <= Q3C_ACTIVE) {
            Com_Printf("Quake III: ");
            Com_Printf(q3l_state_text[state], q3l.name);
            Com_Printf("\n");
        }
    }

    if (state == Q3C_DISCONNECTED) {
        const bool in_map = q3l.map_started;

        Com_Printf("Quake III server %s: %s\n", q3l.name, q3l.c.reason[0] ? q3l.c.reason : "disconnected");
        q3l_close();
        if (in_map)
            Cbuf_AddText(&cmd_buffer, "killserver\n");
        return;
    }

    // a map coming from the server (MAPS FROM THE SERVER)
    if (q3l.downloading) {
        q3l_download_frame();
        return;
    }
    // "donedl" and no gamestate again (a server that doesn't resend it):
    // the one there is, with its map here now
    if (q3l.donedl_time && Sys_Milliseconds() - q3l.donedl_time > 5000) {
        q3l.donedl_time = 0;
        if (!q3l.map_started)
            q3l.gamestate = -1;
    }

    // a gamestate: its map, as a game here
    if (state >= Q3C_PRIMED && q3l.c.gamestate_message != q3l.gamestate) {
        char map[MAX_QPATH];
        int pure;

        q3l.gamestate = q3l.c.gamestate_message;
        Q3C_InfoValue(Q3C_ConfigString(&q3l.c, 0), "mapname", map, sizeof(map));

        // MAPS FROM THE SERVER: a map that isn't here, sent first
        if (!FS_FileExists(va("maps/%s.bsp", map)) && !q3l.downloading) {
            if (!cl_q3_allow_download->integer) {
                Com_Printf("Quake III server %s plays %s, which isn't here (cl_q3_allow_download 0).\n", q3l.name, map);
                CL_Q3Live_Disconnect();
                return;
            }
            if (!q3l_queue_downloads()) {
                Com_Printf("Quake III server %s plays %s, which isn't here, and no baseq3 pak it names is missing to download.\n", q3l.name, map);
                CL_Q3Live_Disconnect();
                return;
            }
            q3l_next_download();
            return;
        }
        pure = q3l_pure();
        if (pure < 0) {
            Com_Printf("Quake III server %s is pure and runs a mod whose files aren't here.\n", q3l.name);
            CL_Q3Live_Disconnect();
            return;
        }
        // the messages before it were the last map's
        q3l.donedl_time = 0;
        while (Q3C_PeekMessage(&q3l.c) && Q3C_PeekMessage(&q3l.c)->seq < q3l.gamestate)
            Q3C_PopMessage(&q3l.c);
        Q_strlcpy(q3l.map, map, sizeof(q3l.map));
        q3l.map_started = false;
        Cbuf_AddText(&cmd_buffer, "q3live_start\n");
        return;
    }

    // our moves: a packet as soon as there is one (16 ms apart), and one
    // every 50 ms whatever, for the acknowledges
    if (q3l.map_started && state >= Q3C_PRIMED) {
        const int since = now - q3l.c.last_packet_time;
        if ((q3l.cmd_pending && since >= 16) || since >= 50) {
            Q3C_SendPacket(&q3l.c, now);
            q3l.cmd_pending = false;
        }
    }
}

// the map of the gamestate, started (q3live_start, queued by the frame above)
static void CL_Q3Live_Start_f(void)
{
    if (!q3l.active || !q3l.map[0])
        return;
    // started first: the game reads the gamestate as the map loads
    q3l.map_started = true;
    if (!SV_PlayQ3Live(q3l.map)) {
        Com_Printf("Quake III server %s plays %s, which isn't here.\n", q3l.name, q3l.map);
        CL_Q3Live_Disconnect();
        return;
    }
}

/*
==============================================================================

THE GAME'S SIDE (server/game.c's game_import_t)

==============================================================================
*/

int CL_Q3Live_ReadMessage(int *seq, void *buffer, int size)
{
    const q3c_message_t *m;
    int n;

    if (!q3l.active || !q3l.map_started || !(m = Q3C_PeekMessage(&q3l.c)))
        return 0;
    n = min(m->len, size);
    memcpy(buffer, m->data, n);
    *seq = m->seq;
    Q3C_PopMessage(&q3l.c);
    return n;
}

void CL_Q3Live_SendCmd(const q3live_cmd_t *in)
{
    q3usercmd_t cmd;
    const int now = Sys_Milliseconds();
    int time, estimate;

    if (!q3l.active || !q3l.map_started)
        return;
    memset(&cmd, 0, sizeof(cmd));

    // its time: the last one's plus its own length - Quake II's client hands
    // over several in a packet, which a clock read now would crowd into a
    // millisecond each - kept to the server's clock (the newest snapshot's
    // time, and the time since it came)
    estimate = Q3C_ServerTime(&q3l.c, now);
    time = q3l.last_cmd_time + max(in->msec, 1);
    if (!q3l.last_cmd_time || abs(time - estimate) > 100)
        time = estimate;
    if (time <= q3l.last_cmd_time)
        time = q3l.last_cmd_time + 1;
    q3l.last_cmd_time = time;
    cmd.serverTime = time;
    cmd.angles[0] = in->angles[0];
    cmd.angles[1] = in->angles[1];
    cmd.angles[2] = in->angles[2];
    cmd.buttons = in->buttons;
    cmd.weapon = in->weapon;
    cmd.forwardmove = in->forwardmove;
    cmd.rightmove = in->rightmove;
    cmd.upmove = in->upmove;
    Q3C_AddCmd(&q3l.c, &cmd, now);
    q3l.cmd_pending = true;
}

/*
Our eye, predicted (OUR MOVE, PREDICTED): false when the server's own view
is the one to show - not in the game yet, following someone, frozen, the
intermission, cl_predict 0.
*/
bool CL_Q3Live_PredictView(vec3_t eye)
{
    const int now = cls.realtime;
    q3c_ps_t ps;
    char value[32];
    const char *sys;
    bool fixed, have_last = false, teleported, team_arena;
    int msec, n, first;
    float stepped = 0, f;
    vec3_t at_last, origin;

    if (!q3l.active || !q3l.map_started || q3l.c.state != Q3C_ACTIVE || !q3l.c.snap_ps_valid ||
        !cl_predict->integer) {
        q3pred.valid = false;
        return false;
    }
    ps = q3l.c.snap_ps;
    if ((ps.pm_flags & Q3PM_FOLLOW) || ps.pm_type >= 4) {   // PM_FREEZE, the intermissions
        q3pred.valid = false;
        return false;
    }
    teleported = ((ps.eFlags ^ q3pred.teleport) & Q3EF_TELEPORT_BIT) != 0;

    sys = Q3C_ConfigString(&q3l.c, 1);
    fixed = atoi(Q3C_InfoValue(sys, "pmove_fixed", value, sizeof(value))) != 0;
    msec = atoi(Q3C_InfoValue(sys, "pmove_msec", value, sizeof(value)));
    if (msec <= 0)
        msec = 8;
    team_arena = !Q_stricmp(Q3C_InfoValue(Q3C_ConfigString(&q3l.c, 0), "gamename", value, sizeof(value)), "missionpack");

    // the moves the server hasn't run yet, from where it says we are
    first = max(q3l.c.cmd_number - Q3C_CMD_BACKUP + 1, 1);
    VectorClear(at_last);
    for (n = first; n <= q3l.c.cmd_number; n++) {
        const q3usercmd_t *cmd = &q3l.c.cmds[n & (Q3C_CMD_BACKUP - 1)];
        float step;
        int fired;

        if (cmd->serverTime <= ps.commandTime)
            continue;
        step = Q3PM_Move(&ps, cmd, fixed, msec, team_arena, &fired);
        // OUR SHOTS AT ONCE: a move's shot shown the first time it is run -
        // the server's echo of it is left out (baseq2 g_q3demo.c LIVE)
        if (fired && n > q3pred.last_fire_cmd) {
            const bool held = q3pred.last_fire_cmd >= n - 4;
            CL_Q3W_LiveShot(ps.weapon, held);
            q3pred.last_fire_cmd = n;
        }
        if (n > q3pred.last_cmd)
            stepped += step;
        if (n == q3pred.last_cmd) {
            VectorCopy(ps.origin, at_last);
            have_last = true;
        }
        // a jump pad sends us flying; a teleporter: the server's to show
        if (Q3PM_TouchTriggers(&ps, q3l.c.triggers, q3l.c.num_triggers))
            break;
    }

    // a new snapshot: what it changed of the last prediction, fading out
    if (q3l.c.snap_count != q3pred.snap_count) {
        if (q3pred.valid && have_last && !teleported) {
            vec3_t delta;
            float len;

            VectorSubtract(q3pred.last_origin, at_last, delta);
            len = VectorLength(delta);
            if (len > Q3PRED_MAX_ERROR) {
                VectorClear(q3pred.error);
            } else if (len > 0.1f) {
                f = 1.0f - (float)(now - q3pred.error_time) / Q3PRED_ERROR_DECAY;
                VectorScale(q3pred.error, f > 0 ? f : 0, q3pred.error);
                VectorAdd(q3pred.error, delta, q3pred.error);
                q3pred.error_time = now;
            }
        } else if (teleported) {
            VectorClear(q3pred.error);
            q3pred.step = 0;
        }
        q3pred.snap_count = q3l.c.snap_count;
        q3pred.teleport = q3l.c.snap_ps.eFlags;
    }

    // a step up a new move took: eased in
    if (stepped > 0 && ps.groundEntityNum != 1023) {
        f = 1.0f - (float)(now - q3pred.step_time) / Q3PRED_STEP_TIME;
        q3pred.step = (f > 0 ? q3pred.step * f : 0) + stepped;
        if (q3pred.step > 32)
            q3pred.step = 32;
        q3pred.step_time = now;
    }

    q3pred.last_cmd = q3l.c.cmd_number;
    VectorCopy(ps.origin, q3pred.last_origin);
    q3pred.valid = true;

    // the eye
    VectorCopy(ps.origin, origin);
    f = 1.0f - (float)(now - q3pred.error_time) / Q3PRED_ERROR_DECAY;
    if (f > 0)
        VectorMA(origin, f, q3pred.error, origin);
    f = 1.0f - (float)(now - q3pred.step_time) / Q3PRED_STEP_TIME;
    if (f > 0)
        origin[2] -= q3pred.step * f;
    VectorSet(eye, origin[0], origin[1], origin[2] + ps.viewheight);
    return true;
}

void CL_Q3Live_Command(const char *text)
{
    if (q3l.active && text && *text)
        Q3C_AddCommand(&q3l.c, text);
}

int CL_Q3Live_ClientNum(void)
{
    return q3l.active && q3l.c.state >= Q3C_PRIMED ? q3l.c.client_num : -1;
}

/*
==============================================================================

JOINING

==============================================================================
*/

static void CL_Q3Connect_f(void)
{
    char userinfo[Q3C_MAX_STRING];
    netadr_t address;

    if (Cmd_Argc() != 2) {
        Com_Printf("Usage: %s <address[:port]>   (a Quake III Arena server; 27960 when no port)\n", Cmd_Argv(0));
        return;
    }
    if (!NET_StringToAdr(Cmd_Argv(1), &address, 27960) || address.type != NA_IP) {
        Com_Printf("Bad Quake III server address: %s\n", Cmd_Argv(1));
        return;
    }

    // whatever is playing, gone now - before this connection starts, so
    // leaving that game doesn't leave this server (CL_Disconnect)
    if (q3l.active)
        CL_Q3Live_Disconnect();
    if (sv_running->integer)
        SV_Shutdown("Server was killed.\n", ERR_DISCONNECT);
    if (cls.state > ca_disconnected)
        CL_Disconnect(ERR_DISCONNECT);

    NET_Config(NET_CLIENT);
    memset(&q3l, 0, sizeof(q3l));
    q3l.address = address;
    q3l.gamestate = -1;
    q3l.last_state = Q3C_DISCONNECTED;
    Q_strlcpy(q3l.name, Cmd_Argv(1), sizeof(q3l.name));
    q3l_userinfo(userinfo, sizeof(userinfo));

    memset(&q3pred, 0, sizeof(q3pred));
    Q3C_Init(&q3l.c, q3l_send, NULL);
    Q3C_Connect(&q3l.c, userinfo, (int)(Q_rand() & 0xffff), Sys_Milliseconds());
    q3l.active = true;
}

void CL_Q3Live_Init(void)
{
    cl_q3_allow_download = Cvar_Get("cl_q3_allow_download", "1", CVAR_ARCHIVE);
    Cmd_AddCommand("q3connect", CL_Q3Connect_f);
    Cmd_AddCommand("q3live_start", CL_Q3Live_Start_f);
}
