/*
Copyright (C) 1999-2005 Id Software, Inc.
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
A CLIENT OF QUAKE III'S OWN SERVERS (Matt, 2026-12-08: "lets make joining
work"): the connection to a Quake III Arena 1.32 server (protocol 68, the
one every server still speaks), as ioquake3's client makes it -
qcommon/net_chan.c, msg.c, huffman.c, client/cl_main.c, cl_input.c,
cl_net_chan.c, cl_parse.c and files.c (the pure checksums) - and nothing
else: no sockets, files or engine. Its user sends the packets it is given
(send), hands it each packet that comes back (Q3C_Packet), and takes the
server's messages, as Quake III's demos store them (the reader in baseq2
g_q3demo.c draws them), from its queue.

  - Q3C_Connect: "getchallenge" until "challengeResponse", then "connect"
    with the userinfo (adaptively Huffman packed) until "connectResponse".
  - Then the netchan: sequenced packets, the server's large ones in
    fragments; the old protocol's scrambling both ways (cl_net_chan.c).
  - What it reads of each message, as the client must: the server commands
    (kept: the scrambling's key, and the acknowledge it sends back), the
    gamestate (configstrings, the checksum feed, the client number) and
    each snapshot's time. Every message goes to the queue whole.
  - Q3C_SendCmd: a usercmd, each packet carrying the ones since the packet
    before last (as cl_packetdup 1), keyed as cl_input.c keys them.
  - Q3C_PurePaks: the "cp" a pure server wants: each local pak's checksums,
    made from its file list with the server's feed.
*/

#ifndef Q3CLIENT_H
#define Q3CLIENT_H

#include <stdbool.h>

#define Q3C_PROTOCOL            68
#define Q3C_MAX_MSGLEN          16384
#define Q3C_MAX_RELIABLE        64      // MAX_RELIABLE_COMMANDS
#define Q3C_MAX_STRING          1024    // MAX_STRING_CHARS
#define Q3C_MAX_CONFIGSTRINGS   1024
#define Q3C_CMD_BACKUP          64
#define Q3C_QUEUE               64      // server messages waiting for the reader
#define Q3C_MAX_PAKS            64

typedef enum {
    Q3C_DISCONNECTED,
    Q3C_CHALLENGING,    // getchallenge sent
    Q3C_CONNECTING,     // connect sent
    Q3C_CONNECTED,      // in the netchan, no gamestate yet
    Q3C_PRIMED,         // the gamestate
    Q3C_ACTIVE          // a snapshot: in the game
} q3c_state_t;

// usercmd_t: angles as ANGLE2SHORT, moves -127..127, Quake III's buttons
typedef struct {
    int             serverTime;
    int             angles[3];
    int             buttons;
    int             weapon;
    int             forwardmove, rightmove, upmove;
} q3usercmd_t;

#define Q3C_BUTTON_ATTACK       1
#define Q3C_BUTTON_TALK         2
#define Q3C_BUTTON_USE_HOLDABLE 4
#define Q3C_BUTTON_GESTURE      8
#define Q3C_BUTTON_WALKING      16
#define Q3C_BUTTON_ANY          2048

// playerState_t, as a snapshot sends it (msg.c playerStateFields)
typedef struct {
    int             commandTime, pm_type, bobCycle, pm_flags, pm_time;
    float           origin[3], velocity[3];
    int             weaponTime, gravity, speed, delta_angles[3], groundEntityNum;
    int             legsTimer, legsAnim, torsoTimer, torsoAnim, movementDir;
    float           grapplePoint[3];
    int             eFlags, eventSequence, events[2], eventParms[2], externalEvent, externalEventParm;
    int             clientNum, weapon, weaponstate;
    float           viewangles[3];
    int             viewheight, damageEvent, damageYaw, damagePitch, damageCount;
    int             stats[16], persistant[16], ammo[16], powerups[16];
    int             generic1, loopSound, jumppad_ent;
} q3c_ps_t;

#define Q3C_PS_BACKUP   32      // snapshots' player states kept, for a delta from one

// a jump pad or a teleporter (ET_PUSH_TRIGGER, ET_TELEPORT_TRIGGER), from the
// gamestate's baselines: its brush model ("*N") and a pad's launch velocity
// (origin2) - what the client's prediction touches (cg_predict.c
// CG_TouchTriggerPrediction)
typedef struct {
    int             number, type, model;
    float           push[3];
} q3c_trigger_t;

#define Q3C_ET_PUSH_TRIGGER     8
#define Q3C_ET_TELEPORT_TRIGGER 9
#define Q3C_MAX_TRIGGERS        128

// one local pak, as Q3C_PakInfo makes it
typedef struct {
    unsigned        crcs_count;
    unsigned        *crcs;          // its files' CRCs (those with a size), in its directory's order
    int             checksum;       // without the feed: sv_paks' numbers
    bool            has_cgame, has_ui;  // vm/cgame.qvm, vm/ui.qvm
} q3c_pak_t;

typedef struct {
    int             seq;            // the server's message number
    int             len;
    unsigned char   *data;          // after the netchan header: a demo's message
} q3c_message_t;

typedef struct q3client_s {
    q3c_state_t     state;
    void            (*send)(void *ctx, const unsigned char *data, int len);
    void            *ctx;
    char            userinfo[Q3C_MAX_STRING];
    char            reason[256];    // why it was dropped, if it was

    // the handshake
    int             qport, client_challenge, challenge;
    int             connect_time, connect_count;

    // the netchan
    int             outgoing_sequence, incoming_sequence;
    int             fragment_sequence, fragment_length;
    unsigned char   fragment_buffer[Q3C_MAX_MSGLEN];

    // reliable commands, both ways
    int             reliable_sequence, reliable_acknowledge;
    char            reliable_commands[Q3C_MAX_RELIABLE][Q3C_MAX_STRING];
    int             server_command_sequence;
    char            server_commands[Q3C_MAX_RELIABLE][Q3C_MAX_STRING];
    int             server_message_sequence;

    // the gamestate
    char            *configstrings[Q3C_MAX_CONFIGSTRINGS];
    int             server_id, checksum_feed, client_num;
    int             gamestate_message;      // its message number
    q3c_trigger_t   triggers[Q3C_MAX_TRIGGERS];
    int             num_triggers;

    // snapshots
    int             snap_server_time, snap_received, snap_message;
    bool            snap_valid;
    q3c_ps_t        snap_ps;                // our player, as the newest snapshot has us
    bool            snap_ps_valid;
    int             snap_count;             // snapshots read: a new one since you last looked
    q3c_ps_t        ps_backup[Q3C_PS_BACKUP];   // by message number
    int             ps_backup_msg[Q3C_PS_BACKUP];
    int             last_heard;             // the last packet from the server

    // usercmds
    q3usercmd_t     cmds[Q3C_CMD_BACKUP];
    int             cmd_number;
    int             packet_cmd[32];         // cmd_number at each packet (outgoing_sequence & 31)
    int             last_packet_time;

    // a download (cl_parse.c CL_ParseDownload): the file as it comes, kept
    // in memory until it is whole (dl_done) - or refused (dl_error)
    bool            dl_active, dl_done;
    int             dl_block, dl_size, dl_count;
    unsigned char   *dl_data;
    int             dl_cap;
    char            dl_error[256];

    // the reader's queue
    q3c_message_t   queue[Q3C_QUEUE];
    int             queue_head, queue_count;

    void            *huff;                  // the message code's tree (q3huff_tree_t)
} q3client_t;

void            Q3C_Init(q3client_t *c, void (*send)(void *ctx, const unsigned char *data, int len), void *ctx);
void            Q3C_Free(q3client_t *c);
void            Q3C_Connect(q3client_t *c, const char *userinfo, int qport, int now);
void            Q3C_Disconnect(q3client_t *c);
void            Q3C_Frame(q3client_t *c, int now);
void            Q3C_Packet(q3client_t *c, const unsigned char *data, int len, int now);
void            Q3C_AddCommand(q3client_t *c, const char *cmd);
int             Q3C_ServerTime(const q3client_t *c, int now);
void            Q3C_AddCmd(q3client_t *c, const q3usercmd_t *cmd, int now);  // kept for the next packet
void            Q3C_SendCmd(q3client_t *c, const q3usercmd_t *cmd, int now); // ...and a packet now
void            Q3C_SendPacket(q3client_t *c, int now);
const char      *Q3C_ConfigString(const q3client_t *c, int index);
const q3c_message_t *Q3C_PeekMessage(const q3client_t *c);
void            Q3C_PopMessage(q3client_t *c);
const char      *Q3C_InfoValue(const char *info, const char *key, char *out, int size);

// a file from the server ("baseq3/map_x.pk3": "download", then each block
// acknowledged with "nextdl"); Q3C_EndDownload frees it
void            Q3C_BeginDownload(q3client_t *c, const char *remote);
void            Q3C_EndDownload(q3client_t *c);
#define Q3C_MAX_DOWNLOAD    (256 * 1024 * 1024)

// pure servers: a pak from its zip directory's tail (the end of the file,
// at least its central directory and end record), then the "cp"
bool            Q3C_PakInfo(const unsigned char *tail, int len, q3c_pak_t *pak);
void            Q3C_FreePak(q3c_pak_t *pak);
// 1: "cp" queued; 0: the server isn't pure; -1: it is, and its cgame's pak isn't here
int             Q3C_PurePaks(q3client_t *c, const q3c_pak_t *paks, int count);

#endif // Q3CLIENT_H
