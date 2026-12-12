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
// cl_parse.c  -- parse a message received from the server

#include "client.h"

/*
=====================================================================

  DELTA FRAME PARSING

=====================================================================
*/

// bits is 64 bits wide because the rerelease protocol adds a fifth bits byte.
// Every other protocol writes at most 32 of them and is unaffected.
static inline void CL_ParseDeltaEntity(server_frame_t  *frame,
                                       int             newnum,
                                       entity_state_t  *old,
                                       uint64_t        bits)
{
    entity_state_t    *state;

    // suck up to MAX_EDICTS for servers that don't cap at MAX_PACKET_ENTITIES
    if (frame->numEntities >= MAX_EDICTS) {
        Com_Error(ERR_DROP, "%s: MAX_EDICTS exceeded", __func__);
    }

    state = &cl.entityStates[cl.numEntityStates & PARSE_ENTITIES_MASK];
    cl.numEntityStates++;
    frame->numEntities++;

#if USE_DEBUG
    if (cl_shownet->integer > 2 && bits) {
        MSG_ShowDeltaEntityBits((int)bits);
        Com_LPrintf(PRINT_DEVELOPER, "\n");
    }
#endif

    if (cl.kex_protocol)
        CL_KexDemo_ParseDeltaEntity(old, state, newnum, bits);
    else
        MSG_ParseDeltaEntity(old, state, newnum, (int)bits, cl.esFlags);

    // shuffle previous origin to old. U_OLDORIGIN is bit 24 in both protocols.
    if (!(bits & U_OLDORIGIN) && !(state->renderfx & RF_BEAM))
        VectorCopy(old->origin, state->old_origin);
}

// Trace of the entity deltas parsed in the current frame. Dumped by
// CL_ParseServerMessage if the message overruns, to show where the list
// diverged from the byte offsets the server actually wrote.
#define ENT_TRACE_MAX 32
static size_t   ent_trace_off[ENT_TRACE_MAX];
static int      ent_trace_num[ENT_TRACE_MAX];
static uint64_t ent_trace_bits[ENT_TRACE_MAX];
static int      ent_trace_n;

// Read one entity's delta header in whichever protocol is in use. Rerelease
// demos have an extra bits byte and are the reason bits is 64 bits wide.
static inline int CL_ParseEntityBits(uint64_t *bits)
{
    int number, narrow;

    if (cl.kex_protocol)
        return CL_KexDemo_ParseEntityBits(bits);

    number = MSG_ParseEntityBits(&narrow);
    *bits = (uint32_t)narrow;
    return number;
}

static void CL_ParsePacketEntities(server_frame_t *oldframe,
                                   server_frame_t *frame)
{
    int            newnum;
    uint64_t       bits;
    entity_state_t    *oldstate;
    int            oldindex, oldnum;
    int i;

    frame->firstEntity = cl.numEntityStates;
    frame->numEntities = 0;

    ent_trace_n = 0;

    // delta from the entities present in oldframe
    oldindex = 0;
    oldstate = NULL;
    if (!oldframe) {
        oldnum = 99999;
    } else {
        if (oldindex >= oldframe->numEntities) {
            oldnum = 99999;
        } else {
            i = oldframe->firstEntity + oldindex;
            oldstate = &cl.entityStates[i & PARSE_ENTITIES_MASK];
            oldnum = oldstate->number;
        }
    }

    while (1) {
        size_t ent_off = msg_read.readcount;
        newnum = CL_ParseEntityBits(&bits);
        if (ent_trace_n < ENT_TRACE_MAX) {
            ent_trace_off[ent_trace_n] = ent_off;
            ent_trace_num[ent_trace_n] = newnum;
            ent_trace_bits[ent_trace_n] = bits;
            ent_trace_n++;
        }
        if (newnum < 0 || newnum >= MAX_EDICTS) {
            Com_Error(ERR_DROP, "%s: bad number: %d", __func__, newnum);
        }

        if (msg_read.readcount > msg_read.cursize) {
            Com_Error(ERR_DROP, "%s: read past end of message", __func__);
        }

        if (!newnum) {
            break;
        }

        while (oldnum < newnum) {
            // one or more entities from the old packet are unchanged
            SHOWNET(3, "   unchanged: %i\n", oldnum);
            CL_ParseDeltaEntity(frame, oldnum, oldstate, 0);

            oldindex++;

            if (oldindex >= oldframe->numEntities) {
                oldnum = 99999;
            } else {
                i = oldframe->firstEntity + oldindex;
                oldstate = &cl.entityStates[i & PARSE_ENTITIES_MASK];
                oldnum = oldstate->number;
            }
        }

        if (bits & U_REMOVE) {
            // the entity present in oldframe is not in the current frame
            SHOWNET(2, "   remove: %i\n", newnum);
            if (oldnum != newnum) {
                Com_DPrintf("U_REMOVE: oldnum != newnum\n");
            }
            if (!oldframe) {
                Com_Error(ERR_DROP, "%s: U_REMOVE with NULL oldframe", __func__);
            }

            // A removed entity reverts to its baseline, including the `solid`
            // that rerelease demos use to pick their origin encoding.
            if (cl.kex_protocol)
                CL_KexDemo_EntityRemoved(newnum);

            oldindex++;

            if (oldindex >= oldframe->numEntities) {
                oldnum = 99999;
            } else {
                i = oldframe->firstEntity + oldindex;
                oldstate = &cl.entityStates[i & PARSE_ENTITIES_MASK];
                oldnum = oldstate->number;
            }
            continue;
        }

        if (oldnum == newnum) {
            // delta from previous state
            SHOWNET(2, "   delta: %i ", newnum);
            CL_ParseDeltaEntity(frame, newnum, oldstate, bits);
            if (!bits) {
                SHOWNET(2, "\n");
            }

            oldindex++;

            if (oldindex >= oldframe->numEntities) {
                oldnum = 99999;
            } else {
                i = oldframe->firstEntity + oldindex;
                oldstate = &cl.entityStates[i & PARSE_ENTITIES_MASK];
                oldnum = oldstate->number;
            }
            continue;
        }

        if (oldnum > newnum) {
            // delta from baseline
            SHOWNET(2, "   baseline: %i ", newnum);
            CL_ParseDeltaEntity(frame, newnum, &cl.baselines[newnum], bits);
            if (!bits) {
                SHOWNET(2, "\n");
            }
            continue;
        }

    }

    // any remaining entities in the old frame are copied over
    while (oldnum != 99999) {
        // one or more entities from the old packet are unchanged
        SHOWNET(3, "   unchanged: %i\n", oldnum);
        CL_ParseDeltaEntity(frame, oldnum, oldstate, 0);

        oldindex++;

        if (oldindex >= oldframe->numEntities) {
            oldnum = 99999;
        } else {
            i = oldframe->firstEntity + oldindex;
            oldstate = &cl.entityStates[i & PARSE_ENTITIES_MASK];
            oldnum = oldstate->number;
        }
    }
}

void CL_ParseFrame(int extrabits)
{
    uint32_t bits, extraflags;
    int     currentframe, deltaframe,
            delta, suppressed;
    server_frame_t  frame, *oldframe;
    player_state_t  *from;
    int     length;

    memset(&frame, 0, sizeof(frame));

    cl.frameflags = 0;

    extraflags = 0;
    if (cl.kex_protocol) {
        // Rerelease frames are shaped like protocol 34's - two full frame
        // numbers and a suppress count - but the frame numbers are not packed
        // with the delta offset, and playerinfo/packetentities still carry
        // their own command bytes inline (read below).
        currentframe = MSG_ReadLong();
        deltaframe = MSG_ReadLong();
        if (MSG_ReadByte())
            cl.frameflags |= FF_SUPPRESSED;
    } else if (cls.serverProtocol > PROTOCOL_VERSION_DEFAULT) {
        bits = MSG_ReadLong();

        currentframe = bits & FRAMENUM_MASK;
        delta = bits >> FRAMENUM_BITS;

        if (delta == 31) {
            deltaframe = -1;
        } else {
            deltaframe = currentframe - delta;
        }

        bits = MSG_ReadByte();

        suppressed = bits & SUPPRESSCOUNT_MASK;
        if (cls.serverProtocol == PROTOCOL_VERSION_Q2PRO) {
            if (suppressed & FF_CLIENTPRED) {
                // CLIENTDROP is implied, don't draw both
                suppressed &= ~FF_CLIENTDROP;
            }
            cl.frameflags |= suppressed;
        } else if (suppressed) {
            cl.frameflags |= FF_SUPPRESSED;
        }
        extraflags = (extrabits << 4) | (bits >> SUPPRESSCOUNT_BITS);
    } else {
        currentframe = MSG_ReadLong();
        deltaframe = MSG_ReadLong();

        // BIG HACK to let old demos continue to work
        if (cls.serverProtocol != PROTOCOL_VERSION_OLD) {
            suppressed = MSG_ReadByte();
            if (suppressed) {
                cl.frameflags |= FF_SUPPRESSED;
            }
        }
    }

    frame.number = currentframe;
    frame.delta = deltaframe;

    if (cls.netchan && cls.netchan->dropped) {
        cl.frameflags |= FF_SERVERDROP;
    }

    // if the frame is delta compressed from data that we no longer have
    // available, we must suck up the rest of the frame, but not use it, then
    // ask for a non-compressed message
    if (deltaframe > 0) {
        oldframe = &cl.frames[deltaframe & UPDATE_MASK];
        from = &oldframe->ps;
        if (deltaframe == currentframe) {
            // old servers may cause this on map change
            Com_DPrintf("%s: delta from current frame\n", __func__);
            cl.frameflags |= FF_BADFRAME;
        } else if (oldframe->number != deltaframe) {
            // the frame that the server did the delta from
            // is too old, so we can't reconstruct it properly.
            Com_DPrintf("%s: delta frame was never received or too old\n", __func__);
            cl.frameflags |= FF_OLDFRAME;
        } else if (!oldframe->valid) {
            // should never happen
            Com_DPrintf("%s: delta from invalid frame\n", __func__);
            cl.frameflags |= FF_BADFRAME;
        } else if (cl.numEntityStates - oldframe->firstEntity >
                   MAX_PARSE_ENTITIES - MAX_PACKET_ENTITIES) {
            Com_DPrintf("%s: delta entities too old\n", __func__);
            cl.frameflags |= FF_OLDENT;
        } else {
            frame.valid = true; // valid delta parse
        }
        if (!frame.valid && cl.frame.valid && cls.demo.playback) {
            Com_DPrintf("%s: recovering broken demo\n", __func__);
            oldframe = &cl.frame;
            from = &oldframe->ps;
            frame.valid = true;
        }
    } else {
        oldframe = NULL;
        from = NULL;
        frame.valid = true; // uncompressed frame
        cl.frameflags |= FF_NODELTA;
    }

    // read areabits
    length = MSG_ReadByte();
    if (length) {
        if (length < 0 || msg_read.readcount + length > msg_read.cursize) {
            Com_Error(ERR_DROP, "%s: read past end of message", __func__);
        }
        if (length > sizeof(frame.areabits)) {
            Com_Error(ERR_DROP, "%s: invalid areabits length", __func__);
        }
        memcpy(frame.areabits, msg_read.data + msg_read.readcount, length);
        msg_read.readcount += length;
        frame.areabytes = length;
    } else {
        frame.areabytes = 0;
    }

    // svc_playerinfo is 17 in both our numbering and KEX's, so this check is
    // the same test either way.
    if (cl.kex_protocol || cls.serverProtocol <= PROTOCOL_VERSION_DEFAULT) {
        if (MSG_ReadByte() != svc_playerinfo) {
            Com_Error(ERR_DROP, "%s: not playerinfo", __func__);
        }
    }

    SHOWNET(2, "%3zu:playerinfo\n", msg_read.readcount - 1);

    // parse playerstate
    if (cl.kex_protocol) {
        // Reads its own flags word - and a second one if the first asks for it
        // - so unlike the others it is not handed a pre-read bits value.
        CL_KexDemo_ParsePlayerstate(from, &frame.ps);
        frame.clientNum = cl.clientNum;
        goto packetentities;
    }

    bits = MSG_ReadWord();
    if (cls.serverProtocol > PROTOCOL_VERSION_DEFAULT) {
        MSG_ParseDeltaPlayerstate_Enhanced(from, &frame.ps, bits, extraflags,
                                           (cl.esFlags & MSG_ES_BYTEINDICES) != 0);
#if USE_DEBUG
        if (cl_shownet->integer > 2 && (bits || extraflags)) {
            MSG_ShowDeltaPlayerstateBits_Enhanced(bits, extraflags);
            Com_LPrintf(PRINT_DEVELOPER, "\n");
        }
#endif
        if (cls.serverProtocol == PROTOCOL_VERSION_Q2PRO) {
            // parse clientNum
            if (extraflags & EPS_CLIENTNUM) {
                frame.clientNum = MSG_ReadByte();
            } else if (oldframe) {
                frame.clientNum = oldframe->clientNum;
            }
        } else {
            frame.clientNum = cl.clientNum;
        }
    } else {
        MSG_ParseDeltaPlayerstate_Default(from, &frame.ps, bits,
                                          (cl.esFlags & MSG_ES_BYTEINDICES) != 0);
#if USE_DEBUG
        if (cl_shownet->integer > 2 && bits) {
            MSG_ShowDeltaPlayerstateBits_Default(bits);
            Com_LPrintf(PRINT_DEVELOPER, "\n");
        }
#endif
        frame.clientNum = cl.clientNum;
    }

packetentities:
    // parse packetentities. svc_packetentities is 18 in both numberings.
    if (cl.kex_protocol || cls.serverProtocol <= PROTOCOL_VERSION_DEFAULT) {
        if (MSG_ReadByte() != svc_packetentities) {
            Com_Error(ERR_DROP, "%s: not packetentities", __func__);
        }
    }

    SHOWNET(2, "%3zu:packetentities\n", msg_read.readcount - 1);

    CL_ParsePacketEntities(oldframe, &frame);

    // save the frame off in the backup array for later delta comparisons
    cl.frames[currentframe & UPDATE_MASK] = frame;

#if USE_DEBUG
    if (cl_shownet->integer > 2) {
        int rtt = 0;
        if (cls.netchan) {
            int seq = cls.netchan->incoming_acknowledged & CMD_MASK;
            rtt = cls.realtime - cl.history[seq].sent;
        }
        Com_LPrintf(PRINT_DEVELOPER, "%3zu:frame:%d  delta:%d  rtt:%d\n",
                    msg_read.readcount - 1, frame.number, frame.delta, rtt);
    }
#endif

    if (!frame.valid) {
        cl.frame.valid = false;
#if USE_FPS
        cl.keyframe.valid = false;
#endif
        return; // do not change anything
    }

    if (!frame.ps.fov) {
        // fail out early to prevent spurious errors later
        Com_Error(ERR_DROP, "%s: bad fov", __func__);
    }

    if (cls.state < ca_precached)
        return;

    cl.oldframe = cl.frame;
    cl.frame = frame;

#if USE_FPS
    if (CL_FRAMESYNC) {
        cl.oldkeyframe = cl.keyframe;
        cl.keyframe = cl.frame;
    }
#endif

    cls.demo.frames_read++;

    if (!cls.demo.seeking)
        CL_DeltaFrame();
}

/*
=====================================================================

  SERVER CONNECTING MESSAGES

=====================================================================
*/

/*
=====================================================================

  OLD CONFIGSTRING LAYOUT

  This fork raised MAX_MODELS from 256 to 512, which moved CS_SOUNDS and every
  section after it up by 256. That is invisible while talking to ourselves, but
  a demo recorded before the change - which is every demo id ever shipped, every
  demo any stock Quake II client ever wrote, and everything recorded by this
  tree before MAX_MODELS was raised - carries the original indices. Played back
  as they are, its sounds land in the model table, its images land in the sound
  table, and so on down the line: the demo runs, but silent and half untextured.

  Demo playback therefore translates the old layout into ours. Which layout a
  given file uses cannot be read off its protocol version (both are 34), so it
  is worked out from the first configstring that lands in a section that moved:
  a sound path arriving where this engine keeps models can only be the old
  layout, and vice versa.

  The model and gun INDEX widths were widened in a separate commit from the
  configstring layout, so a demo recorded in between this tree's own changes has
  one and not the other. The two are therefore tracked apart, and cl_demo_encoding
  can force either or both if the guess ever comes out wrong.

  A live server needs no guess. Overdrive's own server says so in the handshake
  (PROTOCOL_VERSION_OVERDRIVE), so a server that did not is stock Quake II and
  gets both translations from serverdata on. That is all it takes to play on
  vanilla, R1Q2 and Q2PRO servers: the rest of the stream is unchanged.

=====================================================================
*/

// The layout every stock Quake II client and server has used since 3.20.
#define MAX_MODELS_OLD          256
#define CS_MODELS_OLD           32
#define CS_SOUNDS_OLD           (CS_MODELS_OLD + MAX_MODELS_OLD)
#define CS_IMAGES_OLD           (CS_SOUNDS_OLD + MAX_SOUNDS)
#define CS_LIGHTS_OLD           (CS_IMAGES_OLD + MAX_IMAGES)
#define CS_ITEMS_OLD            (CS_LIGHTS_OLD + MAX_LIGHTSTYLES)
#define CS_PLAYERSKINS_OLD      (CS_ITEMS_OLD + MAX_ITEMS)
#define CS_GENERAL_OLD          (CS_PLAYERSKINS_OLD + MAX_CLIENTS)
#define MAX_CONFIGSTRINGS_OLD   (CS_GENERAL_OLD + MAX_GENERAL)

// cl_demo_encoding: -1 detects, otherwise a mask of these two.
#define DEMO_ENC_OLD_CONFIGSTRINGS  1
#define DEMO_ENC_OLD_INDICES        2

// Record which encoding the server or demo uses. The index widths go through
// cl.esFlags, which is what the entity and player state parsers in msg.c read.
static void CL_SetEncoding(bool old_configstrings, bool old_indices)
{
    cl.encoding_known = true;
    cl.old_configstrings = old_configstrings;
    cl.old_indices = old_indices;

    if (old_indices)
        cl.esFlags |= MSG_ES_BYTEINDICES;
    else
        cl.esFlags &= ~MSG_ES_BYTEINDICES;

    Com_DPrintf("%s encoding: %s configstrings, %s model and gun indices\n",
                cls.demo.playback ? "Demo" : "Server",
                old_configstrings ? "original" : "extended",
                old_indices ? "original" : "extended");
}

// The demo flavour of the above, which cl_demo_encoding can override. The
// configstring layout and the width of the model and gun indices moved
// together, in the same change, so one verdict normally drives both.
static void CL_SetDemoEncoding(bool old_configstrings, bool old_indices)
{
    int forced = cl_demo_encoding->integer;

    if (forced >= 0) {
        old_configstrings = (forced & DEMO_ENC_OLD_CONFIGSTRINGS) != 0;
        old_indices = (forced & DEMO_ENC_OLD_INDICES) != 0;
    }

    CL_SetEncoding(old_configstrings, old_indices);
}

int CL_RemapOldConfigstring(int index)
{
    if (index < CS_SOUNDS_OLD)
        return index;   // the fixed strings and the first 256 models: unmoved
    if (index < CS_IMAGES_OLD)
        return CS_SOUNDS + (index - CS_SOUNDS_OLD);
    if (index < CS_LIGHTS_OLD)
        return CS_IMAGES + (index - CS_IMAGES_OLD);
    if (index < CS_ITEMS_OLD)
        return CS_LIGHTS + (index - CS_LIGHTS_OLD);
    if (index < CS_PLAYERSKINS_OLD)
        return CS_ITEMS + (index - CS_ITEMS_OLD);
    if (index < CS_GENERAL_OLD)
        return CS_PLAYERSKINS + (index - CS_PLAYERSKINS_OLD);
    if (index < MAX_CONFIGSTRINGS_OLD)
        return CS_GENERAL + (index - CS_GENERAL_OLD);
    return -1;
}

// Peek at the string this configstring message carries without consuming it.
static bool CL_PeekConfigstringIsSound(void)
{
    char   value[MAX_QPATH];
    size_t saved_read = msg_read.readcount;
    size_t saved_bits = msg_read.bitpos;
    const char *ext;

    MSG_ReadString(value, sizeof(value));

    // put the cursor back so the real read below sees the same bytes
    msg_read.readcount = saved_read;
    msg_read.bitpos = saved_bits;

    ext = COM_FileExtension(value);
    return !Q_stricmp(ext, ".wav") || !Q_stricmp(ext, ".ogg");
}

// Decide, once per level, which layout the demo being played back uses, then
// translate this index into ours. Returns -1 for an index with nowhere to go.
static int CL_DemoConfigstringIndex(int index)
{
    if (!cl.encoding_known) {
        if (cl_demo_encoding->integer >= 0) {
            CL_SetDemoEncoding(false, false);   // the cvar decides both halves
        } else if (index < CS_SOUNDS_OLD) {
            // Identical in both layouts - nothing to learn from it yet.
            return index;
        } else {
            // The first index in a section that moved settles it. Below
            // CS_IMAGES_OLD the old layout keeps sounds and this one keeps
            // models; from there on the old layout keeps images and this one
            // keeps sounds. Either way, a sound path is the tell.
            bool is_sound = CL_PeekConfigstringIsSound();
            bool old;

            if (index < CS_IMAGES_OLD)
                old = is_sound;
            else
                old = !is_sound;

            // The two changes shipped together often enough that the
            // configstring verdict is the best guess available for the index
            // widths as well; cl_demo_encoding exists for when it is not.
            CL_SetDemoEncoding(old, old);
        }
    }

    if (cl.old_configstrings)
        return CL_RemapOldConfigstring(index);

    return index;
}

void CL_ParseConfigstring(int index)
{
    size_t  len, maxlen;
    char    *s;

    // Stock servers, and demos recorded before this fork widened the model
    // table, index the sections above CS_MODELS differently. Rerelease demos
    // have already been remapped by the time they get here.
    if (!cl.kex_protocol && MAX_MODELS != MAX_MODELS_OLD) {
        if (cls.demo.playback)
            index = CL_DemoConfigstringIndex(index);
        else if (cl.old_configstrings)
            index = CL_RemapOldConfigstring(index);
        if (index < 0) {
            MSG_ReadString(NULL, 0);
            return;
        }
    }

    // CS_MODELS_EXT's block too: model indexes past 511 (#52)
    if (!CS_VALID(index)) {
        Com_Error(ERR_DROP, "%s: bad index: %d", __func__, index);
    }

    s = cl.configstrings[index];
    maxlen = CS_SIZE(index);
    len = MSG_ReadString(s, maxlen);

    SHOWNET(2, "    %d \"%s\"\n", index, s);

    if (len >= maxlen) {
        Com_WPrintf(
            "%s: index %d overflowed: %zu > %zu\n",
            __func__, index, len, maxlen - 1);
    }

    if (cls.demo.seeking) {
        Q_SetBit(cl.dcs, index);
        return;
    }

    if (cls.demo.recording && cls.demo.paused) {
        Q_SetBit(cl.dcs, index);
    }

    // do something apropriate
    CL_UpdateConfigstring(index);
}

void CL_ParseBaseline(int index, uint64_t bits)
{
    // Baselines follow the configstrings, so the sniff above has normally
    // settled which encoding this demo uses by now. If one somehow precached
    // nothing that gave it away, assume the original encoding: every demo
    // written before this fork widened its indices uses it, and this fork
    // writes more than enough configstrings to be recognised.
    if (cls.demo.playback && !cl.kex_protocol && MAX_MODELS != MAX_MODELS_OLD &&
        !cl.encoding_known) {
        CL_SetDemoEncoding(true, true);
    }

    if (index < 1 || index >= MAX_EDICTS) {
        Com_Error(ERR_DROP, "%s: bad index: %d", __func__, index);
    }
#if USE_DEBUG
    if (cl_shownet->integer > 2) {
        MSG_ShowDeltaEntityBits((int)bits);
        Com_LPrintf(PRINT_DEVELOPER, "\n");
    }
#endif
    if (cl.kex_protocol)
        CL_KexDemo_ParseDeltaEntity(NULL, &cl.baselines[index], index, bits);
    else
        MSG_ParseDeltaEntity(NULL, &cl.baselines[index], index, (int)bits, cl.esFlags);
}

// instead of wasting space for svc_configstring and svc_spawnbaseline
// bytes, entire game state is compressed into a single stream.
static void CL_ParseGamestate(void)
{
    int        index, bits;

    // the list ends at the SERVER's MAX_CONFIGSTRINGS, which for a stock
    // Q2PRO server is the old layout's
    int end = cl.old_configstrings ? MAX_CONFIGSTRINGS_OLD : MAX_CONFIGSTRINGS;

    while (msg_read.readcount < msg_read.cursize) {
        index = MSG_ReadShort();
        if (index == end) {
            break;
        }
        CL_ParseConfigstring(index);
    }

    while (msg_read.readcount < msg_read.cursize) {
        index = MSG_ParseEntityBits(&bits);
        if (!index) {
            break;
        }
        CL_ParseBaseline(index, (uint32_t)bits);
    }
}

// Server frame interval, in Hz. Ordinary Quake II is 10; the rerelease game
// runs at 40 and says so in its serverdata. cl.servertime is derived straight
// from the frame number, so getting this wrong changes playback speed.
void CL_SetServerFrameTime(int fps)
{
    if (fps < 1 || fps > 1000) {
        if (fps)
            Com_WPrintf("Server reports an unusable frame rate of %d Hz, "
                        "assuming %d.\n", fps, BASE_FRAMERATE);
        fps = BASE_FRAMERATE;
    }

    cl.frametime = 1000 / fps;
    if (cl.frametime < 1)
        cl.frametime = 1;
    cl.frametime_inv = 1.0f / cl.frametime;
#if USE_FPS
    cl.framediv = BASE_FRAMETIME / cl.frametime;
    if (cl.framediv < 1)
        cl.framediv = 1;
#endif
}

// Returns true if the rest of this message - and every message after it - is in
// the Quake II rerelease's command numbering, and must go to CL_KexDemo_ParseMessage.
bool CL_ParseServerData(void)
{
    char    levelname[MAX_QPATH];
    int     i, protocol, attractloop;
    bool    kex;

    Cbuf_Execute(&cl_cmdbuf);          // make sure any stuffed commands are done

    // wipe the client_state_t struct
    CL_ClearState();

    // parse protocol version number
    protocol = MSG_ReadLong();
    cl.servercount = MSG_ReadLong();
    attractloop = MSG_ReadByte();

    Com_DPrintf("Serverdata packet received "
                "(protocol=%d, servercount=%d, attractloop=%d)\n",
                protocol, cl.servercount, attractloop);

    // Wide coordinates (common/msg.c): bit 1 of the attract loop byte, from an
    // Overdrive server on a map past +-4096 (SV_WideCoords) or a demo recorded
    // on one (CL_Record). Every coordinate after this is a long instead of a
    // short. Stock servers and demos only ever send 0 or 1 there.
    msg_read_wide = (attractloop & 2) && !KEX_SUPPORTED(protocol) &&
                    (protocol == PROTOCOL_VERSION_OVERDRIVE || cls.demo.playback);
    if (msg_read_wide)
        Com_DPrintf("Wide (32-bit) coordinates\n");

    // [rerelease] A KEX demo's serverdata is ours with one extra field - a
    // server frame rate byte, here - and then continues identically, so the
    // handoff costs nothing but this branch. Everything past this point in the
    // MESSAGE, though, uses KEX command numbering.
    kex = KEX_SUPPORTED(protocol);
    if (kex) {
        cls.serverProtocol = protocol;
        CL_KexDemo_ParseServerData(protocol);
    } else {
        cl.kex_protocol = 0;

        // An Overdrive server confirms the encoding we asked for in 'connect'.
        // On the wire it is Q2PRO's protocol from here on.
        if (protocol == PROTOCOL_VERSION_OVERDRIVE) {
            if (!cls.demo.playback && !cls.overdrive) {
                Com_Error(ERR_DROP, "Server switched to the Overdrive protocol "
                          "without being asked to.");
            }
            protocol = PROTOCOL_VERSION_Q2PRO;
        } else if (!cls.demo.playback && cls.overdrive) {
            Com_Error(ERR_DROP, "Requested the Overdrive protocol, but server "
                      "returned %d.", protocol);
        }

        // check protocol
        if (cls.serverProtocol != protocol) {
            if (!cls.demo.playback) {
                Com_Error(ERR_DROP, "Requested protocol version %d, but server returned %d.",
                          cls.serverProtocol, protocol);
            }
            // BIG HACK to let demos from release work with the 3.0x patch!!!
            if (protocol < PROTOCOL_VERSION_OLD || protocol > PROTOCOL_VERSION_Q2PRO) {
                Com_Error(ERR_DROP, "Demo uses unsupported protocol version %d.", protocol);
            }
            cls.serverProtocol = protocol;
        }

        // Everything but a rerelease demo runs the game at the standard rate.
        CL_SetServerFrameTime(BASE_FRAMERATE);
    }

    // game directory
    if (MSG_ReadString(cl.gamedir, sizeof(cl.gamedir)) >= sizeof(cl.gamedir)) {
        Com_Error(ERR_DROP, "Oversize gamedir string");
    }

    // never allow demos to change gamedir
    // do not change gamedir if connected to local sever either,
    // as it was already done by SV_InitGame, and changing it
    // here will not work since server is now running
    if (!cls.demo.playback && !sv_running->integer) {
        // pretend it has been set by user, so that 'changed' hook
        // gets called and filesystem is restarted
        Cvar_UserSet("game", cl.gamedir);

        // protect it from modifications while we are connected
        fs_game->flags |= CVAR_ROM;
    }

    // Which entrance the player came through is a LOCAL server fact: SV_SpawnServer
    // sets map_spawnpoint from the "$" half of the map command.  A demo or a remote
    // server never tells us, and leaving the last local value standing would let
    // maps/<map>@<spawnpoint>.cfg fire on a map the player walked into some other
    // way - so clear it rather than inherit it.
    if (cls.demo.playback || !sv_running->integer)
        Cvar_FullSet("map_spawnpoint", "", CVAR_ROM, FROM_CODE);

    // parse player entity number
    cl.clientNum = MSG_ReadShort();

    // get the full level name
    MSG_ReadString(levelname, sizeof(levelname));

    // setup default pmove parameters
    PmoveInit(&cl.pmp);
    cl.pmp.rerelease = Q_strHas(cl.gamedir, "rerelease");

    // frame times were set above, from the rate the demo or server announced

    // setup default server state
    cl.serverstate = ss_game;

    if (cls.serverProtocol == PROTOCOL_VERSION_R1Q2) {
        i = MSG_ReadByte();
        if (i) {
            Com_Error(ERR_DROP, "'Enhanced' R1Q2 servers are not supported");
        }
        i = MSG_ReadShort();
        // for some reason, R1Q2 servers always report the highest protocol
        // version they support, while still using the lower version
        // client specified in the 'connect' packet. oh well...
        if (!R1Q2_SUPPORTED(i)) {
            Com_WPrintf(
                "R1Q2 server reports unsupported protocol version %d.\n"
                "Assuming it really uses our current client version %d.\n"
                "Things will break if it does not!\n", i, PROTOCOL_VERSION_R1Q2_CURRENT);
            clamp(i, PROTOCOL_VERSION_R1Q2_MINIMUM, PROTOCOL_VERSION_R1Q2_CURRENT);
        }
        Com_DPrintf("Using minor R1Q2 protocol version %d\n", i);
        cls.protocolVersion = i;
        MSG_ReadByte(); // used to be advanced deltas
        i = MSG_ReadByte();
        if (i) {
            Com_DPrintf("R1Q2 strafejump hack enabled\n");
            cl.pmp.strafehack = true;
        }
        cl.esFlags |= MSG_ES_BEAMORIGIN;
        if (cls.protocolVersion >= PROTOCOL_VERSION_R1Q2_LONG_SOLID) {
            cl.esFlags |= MSG_ES_LONGSOLID;
        }
        cl.pmp.speedmult = 2;
    } else if (cls.serverProtocol == PROTOCOL_VERSION_Q2PRO) {
        i = MSG_ReadShort();
        if (!Q2PRO_SUPPORTED(i)) {
            Com_Error(ERR_DROP,
                      "Q2PRO server reports unsupported protocol version %d.\n"
                      "Current client version is %d.", i, PROTOCOL_VERSION_Q2PRO_CURRENT);
        }
        Com_DPrintf("Using minor Q2PRO protocol version %d\n", i);
        cls.protocolVersion = i;
        i = MSG_ReadByte();
        if (cls.protocolVersion >= PROTOCOL_VERSION_Q2PRO_SERVER_STATE) {
            Com_DPrintf("Q2PRO server state %d\n", i);
            cl.serverstate = i;
        }
        i = MSG_ReadByte();
        if (i) {
            Com_DPrintf("Q2PRO strafejump hack enabled\n");
            cl.pmp.strafehack = true;
        }
        i = MSG_ReadByte(); //atu QWMod
        if (i) {
            Com_DPrintf("Q2PRO QW mode enabled\n");
            PmoveEnableQW(&cl.pmp);
        }
        cl.esFlags |= MSG_ES_UMASK;
        if (cls.protocolVersion >= PROTOCOL_VERSION_Q2PRO_LONG_SOLID) {
            cl.esFlags |= MSG_ES_LONGSOLID;
        }
        if (cls.protocolVersion >= PROTOCOL_VERSION_Q2PRO_BEAM_ORIGIN) {
            cl.esFlags |= MSG_ES_BEAMORIGIN;
        }
        if (cls.protocolVersion >= PROTOCOL_VERSION_Q2PRO_SHORT_ANGLES) {
            cl.esFlags |= MSG_ES_SHORTANGLES;
        }
        if (cls.protocolVersion >= PROTOCOL_VERSION_Q2PRO_WATERJUMP_HACK) {
            i = MSG_ReadByte();
            if (i) {
                Com_DPrintf("Q2PRO waterjump hack enabled\n");
                cl.pmp.waterhack = true;
            }
        }
        cl.pmp.speedmult = 2;
        cl.pmp.flyhack = true; // fly hack is unconditionally enabled
        cl.pmp.flyfriction = 4;
    }

    // A live server that did not offer Overdrive's protocol is stock Quake II:
    // translate its configstrings and read its model indices as bytes. A
    // demo's encoding is worked out from its first configstrings instead.
    if (!cls.demo.playback && !kex && MAX_MODELS != MAX_MODELS_OLD)
        CL_SetEncoding(!cls.overdrive, !cls.overdrive);

    if (cl.clientNum == -1) {
        SCR_PlayCinematic(levelname);
    } else {
        // seperate the printfs so the server message can have a color
        Con_Printf(
            "\n\n"
            "\35\36\36\36\36\36\36\36\36\36\36\36"
            "\36\36\36\36\36\36\36\36\36\36\36\36"
            "\36\36\36\36\36\36\36\36\36\36\36\37"
            "\n\n");

        Com_SetColor(COLOR_ALT);
        Com_Printf("%s\n", levelname);
        Com_SetColor(COLOR_NONE);

        // make sure clientNum is in range
        if (cl.clientNum < 0 || cl.clientNum >= MAX_CLIENTS) {
            cl.clientNum = CLIENTNUM_NONE;
        }
    }

    return kex;
}

/*
=====================================================================

ACTION MESSAGES

=====================================================================
*/

tent_params_t   te;
mz_params_t     mz;
snd_params_t    snd;

static void CL_ParseTEntPacket(void)
{
    int i;

    te.type = MSG_ReadByte();

    switch (te.type) {
    case TE_BLOOD:
    case TE_GUNSHOT:
    case TE_SPARKS:
    case TE_BULLET_SPARKS:
    case TE_SCREEN_SPARKS:
    case TE_SHIELD_SPARKS:
    case TE_SHOTGUN:
    case TE_BLASTER:
	case TE_HYPERBLASTER:
    case TE_GREENBLOOD:
    case TE_BLASTER2:
	case TE_FLECHETTE:
    case TE_HEATBEAM_SPARKS:
    case TE_HEATBEAM_STEAM:
    case TE_MOREBLOOD:
    case TE_ELECTRIC_SPARKS:
    case TE_BERSERK_SLAM:
    case TE_Q3_BULLET:
    case TE_Q3_SHOTGUN:
    case TE_Q3_PLASMA_EXPLOSION:
    case TE_TA_NAIL:
    case TE_TA_CHAINGUN:
        MSG_ReadPos(te.pos1);
        MSG_ReadDir(te.dir);
        break;

    case TE_SPLASH:
    case TE_LASER_SPARKS:
    case TE_WELDING_SPARKS:
    case TE_TUNNEL_SPARKS:
        te.count = MSG_ReadByte();
        MSG_ReadPos(te.pos1);
        MSG_ReadDir(te.dir);
        te.color = MSG_ReadByte();
        break;

    case TE_BLUEHYPERBLASTER:
    case TE_RAILTRAIL:
    case TE_BUBBLETRAIL:
    case TE_DEBUGTRAIL:
    case TE_BUBBLETRAIL2:
    case TE_BFG_LASER:
    case TE_Q3_RAILTRAIL:
        MSG_ReadPos(te.pos1);
        MSG_ReadPos(te.pos2);
        break;

    case TE_GRENADE_EXPLOSION:
    case TE_GRENADE_EXPLOSION_WATER:
    case TE_EXPLOSION2:
    case TE_PLASMA_EXPLOSION:
    case TE_ROCKET_EXPLOSION:
    case TE_ROCKET_EXPLOSION_WATER:
    case TE_EXPLOSION1:
    case TE_EXPLOSION1_NP:
    case TE_EXPLOSION1_BIG:
    case TE_BFG_EXPLOSION:
    case TE_BFG_BIGEXPLOSION:
    case TE_BOSSTPORT:
    case TE_PLAIN_EXPLOSION:
    case TE_CHAINFIST_SMOKE:
    case TE_TRACKER_EXPLOSION:
    case TE_TELEPORT_EFFECT:
    case TE_DBALL_GOAL:
    case TE_WIDOWSPLASH:
    case TE_NUKEBLAST:
    case TE_Q3_ROCKET_EXPLOSION:
    case TE_Q3_GRENADE_EXPLOSION:
    case TE_Q3_BFG_EXPLOSION:
    case TE_Q3_GIBS:
    case TE_TA_KAMIKAZE:
    case TE_TA_PROX_EXPLOSION:
    case TE_TA_JUICED:
        MSG_ReadPos(te.pos1);
        break;

    case TE_PARASITE_ATTACK:
    case TE_MEDIC_CABLE_ATTACK:
    case TE_HEATBEAM:
    case TE_MONSTER_HEATBEAM:
    case TE_LIGHTNING_BEAM:
        te.entity1 = MSG_ReadShort();
        MSG_ReadPos(te.pos1);
        MSG_ReadPos(te.pos2);
        break;

    case TE_GRAPPLE_CABLE:
        te.entity1 = MSG_ReadShort();
        MSG_ReadPos(te.pos1);
        MSG_ReadPos(te.pos2);
        MSG_ReadPos(te.offset);
        break;

    case TE_LIGHTNING:
    case TE_Q3_LIGHTNING:   // entity2: whether it hit anything
        te.entity1 = MSG_ReadShort();
        te.entity2 = MSG_ReadShort();
        MSG_ReadPos(te.pos1);
        MSG_ReadPos(te.pos2);
        break;

    case TE_FLASHLIGHT:
        MSG_ReadPos(te.pos1);
        te.entity1 = MSG_ReadShort();
        break;

    // Quake III's grappling hook out: its owner, the hook, where it is
    case TE_Q3_GRAPPLE:
        te.entity1 = MSG_ReadShort();
        te.entity2 = MSG_ReadShort();
        MSG_ReadPos(te.pos1);
        break;

    // where it went off, its surface, who fired it, the server's muzzle
    case TE_Q3_PLASMA_UNSEEN:
        MSG_ReadPos(te.pos1);
        MSG_ReadDir(te.dir);
        te.entity1 = MSG_ReadShort();
        MSG_ReadPos(te.pos2);
        break;

    // Quake 1's, from its own game code (baseq2 g_q1vm_cmds.c): the kind,
    // then Quake 1's payload for it
    case TE_Q1:
        te.q1kind = MSG_ReadByte();
        switch (te.q1kind) {
        case TE_Q1_LIGHTNING1:
        case TE_Q1_LIGHTNING2:
        case TE_Q1_LIGHTNING3:
        case TE_Q1_BEAM:
            te.entity1 = MSG_ReadShort();
            te.entity2 = 0;
            MSG_ReadPos(te.pos1);
            MSG_ReadPos(te.pos2);
            VectorClear(te.offset);
            break;
        case TE_Q1_EXPLOSION2:
        case TE_Q1_CLUSTER:
            MSG_ReadPos(te.pos1);
            te.color = MSG_ReadByte();
            te.count = MSG_ReadByte();
            break;
        case TE_Q1_PARTICLE:
            MSG_ReadPos(te.pos1);
            for (i = 0; i < 3; i++)
                te.dir[i] = MSG_ReadChar() * (1.0f / 16);
            te.count = MSG_ReadByte();
            te.color = MSG_ReadByte();
            break;
        case TE_Q1_MUZZLEFLASH:
            te.entity1 = MSG_ReadShort();
            break;
        default:
            MSG_ReadPos(te.pos1);
            break;
        }
        break;

    // the compass objective marker: where, which icon, and how long for
    case TE_POI:
        MSG_ReadPos(te.pos1);
        te.count = MSG_ReadShort();
        te.time = MSG_ReadShort();
        break;

    // the compass breadcrumb trail - a count then that many positions
    case TE_POI_PATH:
        te.count = MSG_ReadByte();
        if (te.count > MAX_POI_PATH)
            te.count = MAX_POI_PATH;
        for (i = 0; i < te.count; i++)
            MSG_ReadPos(te.path[i]);
        break;

    // directional damage indicators - a count, then a damage byte and a
    // direction for each
    case TE_RUMBLE:
        te.count = MSG_ReadByte();      // the low motor, 0-255
        te.color = MSG_ReadByte();      // the high one
        te.time = MSG_ReadShort();      // msec
        break;

    case TE_DAMAGE_INDICATOR:
        te.count = MSG_ReadByte();
        for (i = 0; i < te.count; i++) {
            vec3_t  dir;
            int     bits = MSG_ReadByte();
            MSG_ReadDir(dir);
            if (i < MAX_DAMAGE_INDICATORS) {
                te.di_bits[i] = bits;
                VectorCopy(dir, te.path[i]);
            }
        }
        if (te.count > MAX_DAMAGE_INDICATORS)
            te.count = MAX_DAMAGE_INDICATORS;
        break;

    case TE_FORCEWALL:
        MSG_ReadPos(te.pos1);
        MSG_ReadPos(te.pos2);
        te.color = MSG_ReadByte();
        break;

    case TE_STEAM:
        te.entity1 = MSG_ReadShort();
        te.count = MSG_ReadByte();
        MSG_ReadPos(te.pos1);
        MSG_ReadDir(te.dir);
        te.color = MSG_ReadByte();
        te.entity2 = MSG_ReadShort();
        if (te.entity1 != -1) {
            te.time = MSG_ReadLong();
        }
        break;

    case TE_WIDOWBEAMOUT:
        te.entity1 = MSG_ReadShort();
        MSG_ReadPos(te.pos1);
        break;

    case TE_FLARE:
        te.entity1 = MSG_ReadShort();
        te.count = MSG_ReadByte();
        MSG_ReadPos(te.pos1);
        MSG_ReadDir(te.dir);
        break;

    default:
        Com_Error(ERR_DROP, "%s: bad type", __func__);
    }
}

// The game DLL writes svc_ numbers as bare integers (g_local.h), because it
// never sees this enum.  If anything is ever INSERTED into svc_ops_t rather
// than appended, that hard-coded 25 silently becomes a different message and
// every monster muzzle flash desynchronises the packet.  Catch it here.
typedef char svc_muzzleflash3_is_25[(svc_muzzleflash3 == 25) ? 1 : -1];

static void CL_ParseMuzzleFlashPacket(int mask)
{
    int entity, weapon;

    entity = MSG_ReadShort();
    if (entity < 1 || entity >= MAX_EDICTS)
        Com_Error(ERR_DROP, "%s: bad entity", __func__);

    weapon = MSG_ReadByte();
    mz.silenced = weapon & mask;
    mz.weapon = weapon & ~mask;
    mz.entity = entity;
    mz.has_dir = false;
}

// [short entity] [short flashtype] [byte dir] - see svc_muzzleflash3.
static void CL_ParseMuzzleFlash3Packet(void)
{
    int entity, weapon;

    entity = MSG_ReadShort();
    if (entity < 1 || entity >= MAX_EDICTS)
        Com_Error(ERR_DROP, "%s: bad entity", __func__);

    weapon = MSG_ReadShort();
    if (weapon < 0 || weapon >= MAX_MUZZLEFLASHES)
        Com_Error(ERR_DROP, "%s: bad flash id", __func__);

    MSG_ReadDir(mz.dir);

    mz.silenced = false;
    mz.weapon = weapon;
    mz.entity = entity;
    mz.has_dir = true;
}

static void CL_ParseStartSoundPacket(void)
{
    int flags, channel, entity;

    flags = MSG_ReadByte();
    if ((flags & (SND_ENT | SND_POS)) == 0)
        Com_Error(ERR_DROP, "%s: neither SND_ENT nor SND_POS set", __func__);

    snd.index = MSG_ReadByte();
    if (snd.index == -1)
        Com_Error(ERR_DROP, "%s: read past end of message", __func__);

    if (flags & SND_VOLUME)
        snd.volume = MSG_ReadByte() / 255.0f;
    else
        snd.volume = DEFAULT_SOUND_PACKET_VOLUME;

    if (flags & SND_ATTENUATION)
        snd.attenuation = MSG_ReadByte() / 64.0f;
    else
        snd.attenuation = DEFAULT_SOUND_PACKET_ATTENUATION;

    if (flags & SND_OFFSET)
        snd.timeofs = MSG_ReadByte() / 1000.0f;
    else
        snd.timeofs = 0;

    if (flags & SND_ENT) {
        // entity relative
        channel = MSG_ReadShort();
        entity = channel >> 3;
        if (entity < 0 || entity >= MAX_EDICTS)
            Com_Error(ERR_DROP, "%s: bad entity: %d", __func__, entity);
        snd.entity = entity;
        snd.channel = channel & 7;
    } else {
        snd.entity = 0;
        snd.channel = 0;
    }

    // positioned in space
    if (flags & SND_POS)
        MSG_ReadPos(snd.pos);

    snd.flags = flags;

    SHOWNET(2, "    %s\n", cl.configstrings[CS_SOUNDS + snd.index]);
}

void CL_ParseReconnect(void)
{
    if (cls.demo.playback) {
        Com_Error(ERR_DISCONNECT, "Server disconnected");
    }

    Com_Printf("Server disconnected, reconnecting\n");

    // free netchan now to prevent `disconnect'
    // message from being sent to server
    if (cls.netchan) {
        Netchan_Close(cls.netchan);
        cls.netchan = NULL;
    }

    CL_Disconnect(ERR_RECONNECT);

    cls.state = ca_challenging;
    cls.connect_time -= CONNECT_FAST;
    cls.connect_count = 0;

    CL_CheckForResend();
}

#if USE_AUTOREPLY
static void CL_CheckForVersion(const char *s)
{
    char *p;

    p = strstr(s, ": ");
    if (!p) {
        return;
    }

    if (strncmp(p + 2, "!version", 8)) {
        return;
    }

    if (cl.reply_time && cls.realtime - cl.reply_time < 120000) {
        return;
    }

    cl.reply_time = cls.realtime;
    cl.reply_delta = 1024 + (Q_rand() & 1023);
}
#endif

// attempt to scan out an IP address in dotted-quad notation and
// add it into circular array of recent addresses
static void CL_CheckForIP(const char *s)
{
    unsigned b1, b2, b3, b4, port;
    netadr_t *a;
    char *p;

    while (*s) {
        if (sscanf(s, "%3u.%3u.%3u.%3u", &b1, &b2, &b3, &b4) == 4 &&
            b1 < 256 && b2 < 256 && b3 < 256 && b4 < 256) {
            p = strchr(s, ':');
            if (p) {
                port = strtoul(p + 1, NULL, 10);
                if (port < 1024 || port > 65535) {
                    break; // privileged or invalid port
                }
            } else {
                port = PORT_SERVER;
            }

            a = &cls.recent_addr[cls.recent_head++ & RECENT_MASK];
            a->type = NA_IP;
            a->ip.u8[0] = b1;
            a->ip.u8[1] = b2;
            a->ip.u8[2] = b3;
            a->ip.u8[3] = b4;
            a->port = BigShort(port);
            break;
        }

        s++;
    }
}

void CL_ParsePrint(void)
{
    int level;
    char s[MAX_STRING_CHARS];
    const char *fmt;

    level = MSG_ReadByte();
    MSG_ReadString(s, sizeof(s));

    SHOWNET(2, "    %i \"%s\"\n", level, s);

    if (level != PRINT_CHAT) {
        Com_Printf("%s", s);
        if (!cls.demo.playback && cl.serverstate != ss_broadcast) {
            COM_strclr(s);
            Cmd_ExecTrigger(s);
        }
        return;
    }

    if (CL_CheckForIgnore(s)) {
        return;
    }

#if USE_AUTOREPLY
    if (!cls.demo.playback && cl.serverstate != ss_broadcast) {
        CL_CheckForVersion(s);
    }
#endif

    CL_CheckForIP(s);

    // disable notify
    if (!cl_chat_notify->integer) {
        Con_SkipNotify(true);
    }

    // filter text
    if (cl_chat_filter->integer) {
        COM_strclr(s);
        fmt = "%s\n";
    } else {
        fmt = "%s";
    }

    Com_LPrintf(PRINT_TALK, fmt, s);

    Con_SkipNotify(false);

    SCR_AddToChatHUD(s);

    // silence MVD spectator chat
    if (cl.serverstate == ss_broadcast && !strncmp(s, "[MVD] ", 6))
        return;

    // play sound
    if (cl_chat_sound->integer > 1)
        S_StartLocalSound_("misc/talk1.wav");
    else if (cl_chat_sound->integer > 0)
        S_StartLocalSound_("misc/talk.wav");
}

void CL_ParseCenterPrint(void)
{
    char s[MAX_STRING_CHARS];

    MSG_ReadString(s, sizeof(s));
    SHOWNET(2, "    \"%s\"\n", s);
    SCR_CenterPrint(s);

    if (!cls.demo.playback && cl.serverstate != ss_broadcast) {
        COM_strclr(s);
        Cmd_ExecTrigger(s);
    }
}

void CL_ParseStuffText(void)
{
    char s[MAX_STRING_CHARS];

    MSG_ReadString(s, sizeof(s));
    SHOWNET(2, "    \"%s\"\n", s);
    // A stufftext is the SERVER - or a demo - running console commands here,
    // unfiltered. When one of them does something drastic nothing else in the
    // log says where it came from, so trace them at developer level. SHOWNET
    // above is not enough: it needs cl_shownet 2, which floods the log with
    // every message in the stream.
    Com_DPrintf("stufftext: \"%s\"\n", s);
    Cbuf_AddText(&cl_cmdbuf, s);
}

void CL_ParseLayout(void)
{
    MSG_ReadString(cl.layout, sizeof(cl.layout));
    SHOWNET(2, "    \"%s\"\n", cl.layout);
}

void CL_ParseInventory(void)
{
    int        i;

    for (i = 0; i < MAX_ITEMS; i++) {
        cl.inventory[i] = MSG_ReadShort();
    }
}

static void CL_ParseDownload(int cmd)
{
    int size, percent, decompressed_size;
    byte *data;

    if (!cls.download.temp[0]) {
        Com_Error(ERR_DROP, "%s: no download requested", __func__);
    }

    // read the data
    size = MSG_ReadShort();
    percent = MSG_ReadByte();
    if (size == -1) {
        CL_HandleDownload(NULL, size, percent, 0);
        return;
    }

    // read optional decompressed packet size
    if (cmd == svc_zdownload) {
#if USE_ZLIB
        if (cls.serverProtocol == PROTOCOL_VERSION_R1Q2) {
            decompressed_size = MSG_ReadShort();
        } else {
            decompressed_size = -1;
        }
#else
        Com_Error(ERR_DROP, "Compressed server packet received, "
                  "but no zlib support linked in.");
#endif
    } else {
        decompressed_size = 0;
    }

    if (size < 0) {
        Com_Error(ERR_DROP, "%s: bad size: %d", __func__, size);
    }

    if (msg_read.readcount + size > msg_read.cursize) {
        Com_Error(ERR_DROP, "%s: read past end of message", __func__);
    }

    data = msg_read.data + msg_read.readcount;
    msg_read.readcount += size;

    CL_HandleDownload(data, size, percent, decompressed_size);
}

static void CL_ParseZPacket(void)
{
#if USE_ZLIB
    sizebuf_t   temp;
    byte        buffer[MAX_MSGLEN];
    int         ret, inlen, outlen;

    if (msg_read.data != msg_read_buffer) {
        Com_Error(ERR_DROP, "%s: recursively entered", __func__);
    }

    inlen = MSG_ReadWord();
    outlen = MSG_ReadWord();

    if (inlen == -1 || outlen == -1 || msg_read.readcount + inlen > msg_read.cursize) {
        Com_Error(ERR_DROP, "%s: read past end of message", __func__);
    }

    if (outlen > MAX_MSGLEN) {
        Com_Error(ERR_DROP, "%s: invalid output length", __func__);
    }

    inflateReset(&cls.z);

    cls.z.next_in = msg_read.data + msg_read.readcount;
    cls.z.avail_in = (uInt)inlen;
    cls.z.next_out = buffer;
    cls.z.avail_out = (uInt)outlen;
    ret = inflate(&cls.z, Z_FINISH);
    if (ret != Z_STREAM_END) {
        Com_Error(ERR_DROP, "%s: inflate() failed with error %d", __func__, ret);
    }

    msg_read.readcount += inlen;

    temp = msg_read;
    SZ_Init(&msg_read, buffer, outlen);
    msg_read.cursize = outlen;

    CL_ParseServerMessage();

    msg_read = temp;
#else
    Com_Error(ERR_DROP, "Compressed server packet received, "
              "but no zlib support linked in.");
#endif
}

#if USE_FPS
static void set_server_fps(int value)
{
    int framediv = value / BASE_FRAMERATE;

    clamp(framediv, 1, MAX_FRAMEDIV);

    cl.frametime = BASE_FRAMETIME / framediv;
    cl.frametime_inv = framediv * BASE_1_FRAMETIME;
    cl.framediv = framediv;

    // fix time delta
    if (cls.state == ca_active) {
        int delta = cl.frame.number - cl.servertime / cl.frametime;
        cl.serverdelta = Q_align(delta, framediv);
    }

    Com_DPrintf("client framediv=%d time=%d delta=%d\n",
                framediv, cl.servertime, cl.serverdelta);
}
#endif

static void CL_ParseSetting(void)
{
    int index q_unused;
    int value q_unused;

    index = MSG_ReadLong();
    value = MSG_ReadLong();

    switch (index) {
#if USE_FPS
    case SVS_FPS:
        set_server_fps(value);
        break;
#endif
    default:
        break;
    }
}

/*
=====================
CL_ParseServerMessage
=====================
*/
void CL_ParseServerMessage(void)
{
    int         cmd = -1, extrabits;
    size_t      readcount = 0;
    // Rolling trace of parsed commands, so a desync can be located without
    // decoding the packet by hand.
    size_t      trace_off[24];
    int         trace_cmd[24];
    int         trace_n = 0;
    int         index;
    uint64_t    bits;

    // [rerelease] Once a KEX demo's serverdata has been seen, every later
    // message in it is in KEX command numbering too.
    if (cl.kex_protocol) {
        CL_KexDemo_ParseMessage();
        return;
    }

#if USE_DEBUG
    if (cl_shownet->integer == 1) {
        Com_LPrintf(PRINT_DEVELOPER, "%zu ", msg_read.cursize);
    } else if (cl_shownet->integer > 1) {
        Com_LPrintf(PRINT_DEVELOPER, "------------------\n");
    }
#endif

//
// parse the message
//
    while (1) {
        if (msg_read.readcount > msg_read.cursize) {
            // Report which command overran. cmd and readcount still hold the
            // previous iteration values, so they name the command that did it.
            // cl_shownet would show this too, but it is compiled out of release
            // builds (USE_DEBUG is Debug-only), and this failure shows up there.
            {
                // Dump the raw packet. The reported svc/te.type are only meaningful
                // if the stream was still aligned; the bytes settle it either way.
                size_t dump_i;
                Com_Printf("---- msg dump, cursize %zu ----\n", msg_read.cursize);
                for (dump_i = 0; dump_i < msg_read.cursize; dump_i++) {
                    Com_Printf("%02x ", msg_read.data[dump_i]);
                    if ((dump_i & 15) == 15)
                        Com_Printf("\n");
                }
                Com_Printf("\n---- end dump ----\n");
                Com_Printf("---- command trace (%d parsed) ----\n", trace_n);
                {
                    int tr_i, tr_first = trace_n > 24 ? trace_n - 24 : 0;
                    for (tr_i = tr_first; tr_i < trace_n; tr_i++)
                        Com_Printf("  off %3zu svc %d\n",
                                   trace_off[tr_i % 24], trace_cmd[tr_i % 24]);
                }
                Com_Printf("---- entity deltas (%d) ----\n", ent_trace_n);
                {
                    int en_i;
                    for (en_i = 0; en_i < ent_trace_n; en_i++)
                        Com_Printf("  off %3zu num %5d bits %016"PRIx64"\n",
                                   ent_trace_off[en_i], ent_trace_num[en_i],
                                   ent_trace_bits[en_i]);
                }
            }
            Com_Error(ERR_DROP, "%s: read past end of server message "
                      "(last svc %d began at %zu, readcount %zu, cursize %zu, te.type %d)",
                      __func__, cmd, readcount, msg_read.readcount, msg_read.cursize,
                      te.type);
        }

        readcount = msg_read.readcount;

        if ((cmd = MSG_ReadByte()) == -1) {
            SHOWNET(1, "%3zu:END OF MESSAGE\n", msg_read.readcount - 1);
            break;
        }

        trace_off[trace_n % 24] = readcount;
        trace_cmd[trace_n % 24] = cmd;
        trace_n++;

        extrabits = cmd >> SVCMD_BITS;
        cmd &= SVCMD_MASK;

#if USE_DEBUG
        if (cl_shownet->integer > 1) {
            MSG_ShowSVC(cmd);
        }
#endif

        // other commands
        switch (cmd) {
        default:
badbyte:
            Com_Error(ERR_DROP, "%s: illegible server message: %d", __func__, cmd);
            break;

        case svc_nop:
            break;

        case svc_disconnect:
            Com_Error(ERR_DISCONNECT, "Server disconnected");
            break;

        case svc_reconnect:
            CL_ParseReconnect();
            return;

        case svc_print:
            CL_ParsePrint();
            break;

        case svc_centerprint:
            CL_ParseCenterPrint();
            break;

        case svc_stufftext:
            CL_ParseStuffText();
            break;

        case svc_serverdata:
            // [rerelease] A KEX demo's first message looks like ours right up
            // to the protocol number inside it, so the switch to KEX command
            // numbering can only happen here, once that number has been read.
            if (CL_ParseServerData()) {
                CL_KexDemo_ParseMessage();
                return;
            }
            continue;

        case svc_configstring:
            index = MSG_ReadShort();
            CL_ParseConfigstring(index);
            break;

        case svc_sound:
            CL_ParseStartSoundPacket();
            // our own Quake III gun's fire sound, already played as predicted
            if (!(snd.flags & SND_ENT) || !CL_Q3W_SkipServerSound(snd.entity, snd.channel))
                S_ParseStartSound();
            break;

        case svc_spawnbaseline:
            index = CL_ParseEntityBits(&bits);
            CL_ParseBaseline(index, bits);
            break;

        case svc_temp_entity:
            CL_ParseTEntPacket();
            CL_ParseTEnt();
            break;

        case svc_muzzleflash:
            CL_ParseMuzzleFlashPacket(MZ_SILENCED);
            // our own Quake III gun's shot, already shown as predicted
            if (!CL_Q3W_SkipServerFlash(mz.entity, mz.weapon))
                CL_MuzzleFlash();
            break;

        case svc_muzzleflash2:
            CL_ParseMuzzleFlashPacket(0);
            CL_MuzzleFlash2();
            break;

        case svc_muzzleflash3:
            CL_ParseMuzzleFlash3Packet();
            CL_MuzzleFlash2();
            break;

        case svc_download:
            CL_ParseDownload(cmd);
            continue;

        case svc_frame:
            CL_ParseFrame(extrabits);
            continue;

        case svc_inventory:
            CL_ParseInventory();
            break;

        case svc_layout:
            CL_ParseLayout();
            break;

        case svc_zpacket:
            if (cls.serverProtocol < PROTOCOL_VERSION_R1Q2) {
                goto badbyte;
            }
            CL_ParseZPacket();
            continue;

        case svc_zdownload:
            if (cls.serverProtocol < PROTOCOL_VERSION_R1Q2) {
                goto badbyte;
            }
            CL_ParseDownload(cmd);
            continue;

        case svc_gamestate:
            if (cls.serverProtocol != PROTOCOL_VERSION_Q2PRO) {
                goto badbyte;
            }
            CL_ParseGamestate();
            continue;

        case svc_setting:
            if (cls.serverProtocol < PROTOCOL_VERSION_R1Q2) {
                goto badbyte;
            }
            CL_ParseSetting();
            continue;
        }

        // if recording demos, copy off protocol invariant stuff
        if (cls.demo.recording && !cls.demo.paused) {
            size_t len = msg_read.readcount - readcount;

            // it is very easy to overflow standard 1390 bytes
            // demo frame with modern servers... attempt to preserve
            // reliable messages at least, assuming they come first
            if (cls.demo.buffer.cursize + len < cls.demo.buffer.maxsize) {
                SZ_Write(&cls.demo.buffer, msg_read.data + readcount, len);
            } else {
                cls.demo.others_dropped++;
            }
        }

        // if running GTV server, add current message
        CL_GTV_WriteMessage(msg_read.data + readcount,
                            msg_read.readcount - readcount);
    }
}

/*
=====================
CL_SeekDemoMessage

A variant of ParseServerMessage that skips over non-important action messages,
used for seeking in demos.
=====================
*/
void CL_SeekDemoMessage(void)
{
    int         cmd, extrabits;
    int         index;

    // [rerelease] KEX renumbered the commands this loop skips over, so seeking
    // in one of those demos has to go through its own dispatch. That one parses
    // everything rather than skipping - the handlers it calls already test
    // cls.demo.seeking where it matters - which is slower but correct.
    if (cl.kex_protocol) {
        CL_KexDemo_SeekMessage();
        return;
    }

#if USE_DEBUG
    if (cl_shownet->integer == 1) {
        Com_LPrintf(PRINT_DEVELOPER, "%zu ", msg_read.cursize);
    } else if (cl_shownet->integer > 1) {
        Com_LPrintf(PRINT_DEVELOPER, "------------------\n");
    }
#endif

//
// parse the message
//
    while (1) {
        if (msg_read.readcount > msg_read.cursize) {
            Com_Error(ERR_DROP, "%s: read past end of server message", __func__);
        }

        if ((cmd = MSG_ReadByte()) == -1) {
            SHOWNET(1, "%3zu:END OF MESSAGE\n", msg_read.readcount - 1);
            break;
        }

        extrabits = cmd >> SVCMD_BITS;
        cmd &= SVCMD_MASK;

#if USE_DEBUG
        if (cl_shownet->integer > 1) {
            MSG_ShowSVC(cmd);
        }
#endif

        // other commands
        switch (cmd) {
        default:
            Com_Error(ERR_DROP, "%s: illegible server message: %d", __func__, cmd);
            break;

        case svc_nop:
            break;

        case svc_disconnect:
        case svc_reconnect:
            Com_Error(ERR_DISCONNECT, "Server disconnected");
            break;

        case svc_print:
            MSG_ReadByte();
            // fall through

        case svc_centerprint:
        case svc_stufftext:
            MSG_ReadString(NULL, 0);
            break;

        case svc_configstring:
            index = MSG_ReadShort();
            CL_ParseConfigstring(index);
            break;

        case svc_sound:
            CL_ParseStartSoundPacket();
            break;

        case svc_temp_entity:
            CL_ParseTEntPacket();
            break;

        case svc_muzzleflash:
        case svc_muzzleflash2:
            CL_ParseMuzzleFlashPacket(0);
            break;

        case svc_muzzleflash3:
            CL_ParseMuzzleFlash3Packet();
            break;

        case svc_frame:
            CL_ParseFrame(extrabits);
            continue;

        case svc_inventory:
            CL_ParseInventory();
            break;

        case svc_layout:
            CL_ParseLayout();
            break;

        }
    }
}
