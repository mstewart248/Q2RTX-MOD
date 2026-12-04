/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
*/

#include "client.h"
#include "client/sound/sound.h"
#include "client/sound/vorbis.h"
#include "common/files.h"
#include "refresh/images.h"

#include <ogg/ogg.h>
#include <theora/theoradec.h>
#include <vorbis/codec.h>

typedef struct
{
    byte	*data;
    int		count;
} cblock_t;

typedef struct
{
    int     s_khz_original;
    int     s_rate;
    int     s_width;
    int     s_channels;

    int     width;
    int     height;

    // order 1 huffman stuff
    int     *hnodes1;	// [256][256][2];
    int     numhnodes1[256];

    int     h_used[512];
    int     h_count[512];

    byte    palette[768];
    bool    palette_active;

    char    file_name[MAX_QPATH];
    qhandle_t file;

    int     start_time; // cls.realtime for first cinematic frame
    int     frame_index;
    int     last_present_time;  // cls.realtime of the last frame actually shown

    // .cin is always 14 fps; the rerelease .ogv carry their own rate (30/1)
    int     fps_num;
    int     fps_den;
} cinematics_t;

static cinematics_t cin = { 0 };

/* A .roq CINEMATIC: DOOM 3'S ID LOGO, one of the attract loop's opening logos
   with Quake II's and Quake III's (common.c Com_StartAttractLoop, "map
   doom3/video/idlogo.roq" / "map baseq3/video/idlogo.roq"; Matt,
   2026-12-02: "randomize it with the quake2 intro cinematic after the engine
   starts if the doom3 content is there"). Played the way Doom 3's main menu
   played it (guis/mainmenu.gui, PlayIntro -> Squishy): the RoQ's picture
   over its 640 x 480 screen, so 4:3 however square the video is (512 x 512);
   the sound of guisounds_idlogo, sound/misc/idlogo_audio.ogg, from the first
   frame (Doom 3 never played a RoQ's own sound); off the screen at 12.4 s.
   The picture is decoded by roq.c, Quake III's videos' decoder. Any other
   .roq plays to its end with its own sound. */
#define CIN_D3_LOGO         "doom3/video/idlogo.roq"
#define CIN_D3_LOGO_SOUND   "doom3/sound/misc/idlogo_audio.ogg"
#define CIN_D3_LOGO_MS      12400   // Squishy's "onTime 12400": the logo's window shut
#define CIN_ROQ_SOUND_LEAD  200     // ms of sound queued ahead of the picture

static struct {
    bool        active;
    int         end_ms;     // 0 = the video's own end
    int16_t     *pcm;       // the sound file, whole, interleaved (NULL = the RoQ's own)
    int         channels, rate, frames;
    int         fed;        // sample frames queued
} cin_roq;

static void CIN_RoQ_Stop(void)
{
    if (!cin_roq.active)
        return;
    cl.image_precache[0] = 0;   // roq.c's picture: RoQ_Close lets it go
    RoQ_Close();
    Z_Free(cin_roq.pcm);
    memset(&cin_roq, 0, sizeof(cin_roq));
}

// the sound file up to a little past the picture, so a stall never runs it
// ahead by more than that
static void CIN_RoQ_Feed(void)
{
    if (!cin_roq.pcm)
        return;

    int want = (int)((int64_t)(RoQ_Time() + CIN_ROQ_SOUND_LEAD) * cin_roq.rate / 1000);
    want = min(want, cin_roq.frames);

    while (cin_roq.fed < want && S_NeedRawSamples()) {
        const int n = min(want - cin_roq.fed, 4096);

        S_RawSamples(n, cin_roq.rate, 2, cin_roq.channels,
                     (byte *)(cin_roq.pcm + cin_roq.fed * cin_roq.channels), 1.0f);
        cin_roq.fed += n;
    }
}

// id's RoQs were drawn over a 640 x 480 screen whatever their own size -
// Quake III's whole screen, Doom 3's GUI window
float SCR_CinematicAspect(void)
{
    return cin_roq.active ? 4.0f / 3.0f : 0.0f;
}

/* How much of a backlog SCR_RunCinematic is allowed to decode-and-discard in one
   client frame. Theora decode of 1080p measures ~136 fps here, so 8 frames is
   roughly a 60 ms spike in the worst case - noticeable once, and far better than
   the alternative of never catching up at all. */
#define CIN_MAX_CATCHUP_FRAMES      8

/* Past this the client was not running rather than running slowly (minimised, or
   stalled on a load), and chewing through the backlog is wasted work - 10 seconds
   at 30 fps. */
#define CIN_MAX_CATCHUP_BACKLOG     300

/* A 30 fps video must never hold a single frame for this long. If it does, some
   clock has been pinned - see the note in OGV_SyncToAudio for the way that actually
   happened - and the right response is to force the picture forward rather than let
   it sit there. This is a backstop, not the fix: the causes are fixed above, and
   "cl_hd_cinematics_stats 1" reports whenever it fires so a new one cannot hide. */
#define CIN_STALL_WATCHDOG_MS       500

/* Playback health, printed once a second while "cl_hd_cinematics_stats" is set.
   The cvar is read by name rather than registered so this costs nothing when it is
   not in use; "set cl_hd_cinematics_stats 1" at the console is enough to turn it on.
   Skips are the number that matters: a few at a scene change are normal, a steady
   stream means the per-frame cost is over budget. */
typedef struct
{
    int         presented;
    int         skipped;
    int         paused;         // frames held because the console or menu was up
    int         calls;          // times the client ran this in the window
    int         last_frame;      // the frame number the pacing last asked for
    int         last_clock_ms;   // realtime - start_time - av_delay
    int         stalls;          // times the watchdog had to force the picture on
    int         window_start;   // cls.realtime
    uint64_t    decode_us;
    uint64_t    convert_us;
    uint64_t    worst_us;
} cin_stats_t;

static cin_stats_t cin_stats;

static bool CIN_StatsEnabled(void)
{
    return Cvar_VariableValue("cl_hd_cinematics_stats") != 0;
}

static void CIN_StatsReport(void);    // defined with the OGV backend below

// the Theora backend lives further down the file; the cinematic lifecycle
// functions above it need these
static bool      OGV_IsActive(void);
static void      OGV_Shutdown(void);
static void      OGV_PumpAudio(void);
static void      OGV_SyncToAudio(void);
static qhandle_t OGV_ReadNextFrame(void);
static bool      OGV_SkipNextFrame(void);

/*
==================
SCR_StopCinematic
==================
*/
void SCR_StopCinematic(void)
{
    cin.start_time = 0;	// done

    S_UnqueueRawSamples();

    CIN_RoQ_Stop();

    if (cl.image_precache[0])
    {
        R_UnregisterImage(cl.image_precache[0]);
        cl.image_precache[0] = 0;
    }

    OGV_Shutdown();

    if (cin.file)
    {
        FS_CloseFile(cin.file);
        cin.file = 0;
    }
    if (cin.hnodes1)
    {
        Z_Free(cin.hnodes1);
        cin.hnodes1 = NULL;
    }

    // switch the sample rate back to its original value if necessary
    if (cin.s_khz_original != 0)
    {
        Cvar_Set("s_khz", va("%d", cin.s_khz_original));
        cin.s_khz_original = 0;
    }
}

/*
====================
SCR_FinishCinematic

Called when either the cinematic completes, or it is aborted
====================
*/
void SCR_FinishCinematic(void)
{
    SCR_StopCinematic();

    // tell the server to advance to the next map / cinematic
    CL_ClientCommand(va("nextserver %i\n", cl.servercount));
}

//==========================================================================

/*
==================
SmallestNode1
==================
*/
int	SmallestNode1(int numhnodes)
{
    int		i;
    int		best, bestnode;

    best = 99999999;
    bestnode = -1;
    for (i = 0; i < numhnodes; i++)
    {
        if (cin.h_used[i])
            continue;
        if (!cin.h_count[i])
            continue;
        if (cin.h_count[i] < best)
        {
            best = cin.h_count[i];
            bestnode = i;
        }
    }

    if (bestnode == -1)
        return -1;

    cin.h_used[bestnode] = true;
    return bestnode;
}


/*
==================
Huff1TableInit

Reads the 64k counts table and initializes the node trees
==================
*/
void Huff1TableInit(void)
{
    int		prev;
    int		j;
    int		*node, *nodebase;
    byte	counts[256];
    int		numhnodes;

    cin.hnodes1 = Z_Malloc(256 * 256 * 2 * 4);
    memset(cin.hnodes1, 0, 256 * 256 * 2 * 4);

    for (prev = 0; prev < 256; prev++)
    {
        memset(cin.h_count, 0, sizeof(cin.h_count));
        memset(cin.h_used, 0, sizeof(cin.h_used));

        // read a row of counts
        FS_Read(counts, sizeof(counts), cin.file);
        for (j = 0; j < 256; j++)
            cin.h_count[j] = counts[j];

        // build the nodes
        numhnodes = 256;
        nodebase = cin.hnodes1 + prev * 256 * 2;

        while (numhnodes != 511)
        {
            node = nodebase + (numhnodes - 256) * 2;

            // pick two lowest counts
            node[0] = SmallestNode1(numhnodes);
            if (node[0] == -1)
                break;	// no more

            node[1] = SmallestNode1(numhnodes);
            if (node[1] == -1)
                break;

            cin.h_count[numhnodes] = cin.h_count[node[0]] + cin.h_count[node[1]];
            numhnodes++;
        }

        cin.numhnodes1[prev] = numhnodes - 1;
    }
}

/*
==================
Huff1Decompress
==================
*/
cblock_t Huff1Decompress(cblock_t in)
{
    byte		*input;
    byte		*out_p;
    int			nodenum;
    int			count;
    cblock_t	out;
    int			inbyte;
    int			*hnodes, *hnodesbase;
    //int		i;

        // get decompressed count
    count = in.data[0] + (in.data[1] << 8) + (in.data[2] << 16) + (in.data[3] << 24);
    input = in.data + 4;
    out_p = out.data = Z_Malloc(count);

    // read bits

    hnodesbase = cin.hnodes1 - 256 * 2;	// nodes 0-255 aren't stored

    hnodes = hnodesbase;
    nodenum = cin.numhnodes1[0];
    while (count)
    {
        inbyte = *input++;
        //-----------
        if (nodenum < 256)
        {
            hnodes = hnodesbase + (nodenum << 9);
            *out_p++ = nodenum;
            if (!--count)
                break;
            nodenum = cin.numhnodes1[nodenum];
        }
        nodenum = hnodes[nodenum * 2 + (inbyte & 1)];
        inbyte >>= 1;
        //-----------
        if (nodenum < 256)
        {
            hnodes = hnodesbase + (nodenum << 9);
            *out_p++ = nodenum;
            if (!--count)
                break;
            nodenum = cin.numhnodes1[nodenum];
        }
        nodenum = hnodes[nodenum * 2 + (inbyte & 1)];
        inbyte >>= 1;
        //-----------
        if (nodenum < 256)
        {
            hnodes = hnodesbase + (nodenum << 9);
            *out_p++ = nodenum;
            if (!--count)
                break;
            nodenum = cin.numhnodes1[nodenum];
        }
        nodenum = hnodes[nodenum * 2 + (inbyte & 1)];
        inbyte >>= 1;
        //-----------
        if (nodenum < 256)
        {
            hnodes = hnodesbase + (nodenum << 9);
            *out_p++ = nodenum;
            if (!--count)
                break;
            nodenum = cin.numhnodes1[nodenum];
        }
        nodenum = hnodes[nodenum * 2 + (inbyte & 1)];
        inbyte >>= 1;
        //-----------
        if (nodenum < 256)
        {
            hnodes = hnodesbase + (nodenum << 9);
            *out_p++ = nodenum;
            if (!--count)
                break;
            nodenum = cin.numhnodes1[nodenum];
        }
        nodenum = hnodes[nodenum * 2 + (inbyte & 1)];
        inbyte >>= 1;
        //-----------
        if (nodenum < 256)
        {
            hnodes = hnodesbase + (nodenum << 9);
            *out_p++ = nodenum;
            if (!--count)
                break;
            nodenum = cin.numhnodes1[nodenum];
        }
        nodenum = hnodes[nodenum * 2 + (inbyte & 1)];
        inbyte >>= 1;
        //-----------
        if (nodenum < 256)
        {
            hnodes = hnodesbase + (nodenum << 9);
            *out_p++ = nodenum;
            if (!--count)
                break;
            nodenum = cin.numhnodes1[nodenum];
        }
        nodenum = hnodes[nodenum * 2 + (inbyte & 1)];
        inbyte >>= 1;
        //-----------
        if (nodenum < 256)
        {
            hnodes = hnodesbase + (nodenum << 9);
            *out_p++ = nodenum;
            if (!--count)
                break;
            nodenum = cin.numhnodes1[nodenum];
        }
        nodenum = hnodes[nodenum * 2 + (inbyte & 1)];
        inbyte >>= 1;
    }

    if (input - in.data != in.count && input - in.data != in.count + 1)
    {
        Com_Printf("Decompression overread by %li", (input - in.data) - in.count);
    }
    out.count = out_p - out.data;

    return out;
}

extern uint32_t d_8to24table[256];

/*
==================
SCR_ReadNextFrame
==================
*/
qhandle_t SCR_ReadNextFrame(void)
{
    int		r;
    int		command;
    byte	samples[22050 / 14 * 4];
    byte	compressed[0x20000];
    int		size;
    byte	*pic;
    cblock_t	in, huf1;
    int		start, end, count;

    // read the next frame
    r = FS_Read(&command, 4, cin.file);
    if (r == 0)		// we'll give it one more chance
        r = FS_Read(&command, 4, cin.file);

    if (r != 4)
        return 0;
    command = LittleLong(command);
    if (command == 2)
        return 0;	// last frame marker

    if (command == 1)
    {	// read palette
        FS_Read(cin.palette, sizeof(cin.palette), cin.file);
        cin.palette_active = true;
    }

    // decompress the next frame
    FS_Read(&size, 4, cin.file);
    size = LittleLong(size);
    if (size > sizeof(compressed) || size < 1)
        Com_Error(ERR_DROP, "Bad compressed frame size");
    FS_Read(compressed, size, cin.file);

    // read sound
    start = cin.frame_index*cin.s_rate / 14;
    end = (cin.frame_index + 1)*cin.s_rate / 14;
    count = end - start;

    FS_Read(samples, count*cin.s_width*cin.s_channels, cin.file);

    S_RawSamples(count, cin.s_rate, cin.s_width, cin.s_channels, samples, 1.0f);

    in.data = compressed;
    in.count = size;

    huf1 = Huff1Decompress(in);

    pic = huf1.data;

    uint32_t* rgba = Z_Malloc(cin.width * cin.height * 4);
    uint32_t* wptr = rgba;

    for (int y = 0; y < cin.height; y++)
    {
        if (cin.palette_active)
        {
            for (int x = 0; x < cin.width; x++)
            {
                byte* src = cin.palette + (*pic) * 3;
                *wptr = MakeColor(src[0], src[1], src[2], 255);
                pic++;
                wptr++;
            }
        }
        else
        {
            for (int x = 0; x < cin.width; x++)
            {
                *wptr = d_8to24table[*pic];
                pic++;
                wptr++;
            }
        }
    }

    Z_Free(huf1.data);

    cin.frame_index++;

    const char* image_name = va("%s[%d]", cin.file_name, cin.frame_index);
    return R_RegisterRawImage(image_name, cin.width, cin.height, (byte*)rgba, IT_SPRITE,
                              IF_SRGB | IF_NO_MIPMAPS | IF_VIDEO);
}


/*
==================
SCR_RunCinematic

==================
*/
void SCR_RunCinematic(void)
{
    int		frame;
    const uint64_t run_t0 = Sys_Microseconds();

    if (cin.start_time <= 0)
        return;

    if (cin.frame_index == -1)
        return; // static image

    if (cin_roq.active)
    {
        if (cls.key_dest != KEY_GAME)
        {
            // held under the menu or console, as the others are; its sound
            // goes on from the picture afterwards
            RoQ_Hold();
            S_UnqueueRawSamples();
            cin_roq.fed = min((int)((int64_t)RoQ_Time() * cin_roq.rate / 1000), cin_roq.frames);
            return;
        }

        // (closed under the menu: Quake III's campaign video page took the decoder)
        bool more = RoQ_IsOpen() && RoQ_Update();
        if (more && cin_roq.end_ms && RoQ_Time() >= cin_roq.end_ms)
            more = false;
        if (!more)
        {
            SCR_FinishCinematic();
            cin.start_time = 1;	// hack to get the black screen behind loading
            SCR_BeginLoadingPlaque();
            cin.start_time = 0;
            return;
        }

        CIN_RoQ_Feed();
        cl.image_precache[0] = RoQ_Image(NULL, NULL);
        return;
    }

    cin_stats.calls++;
    CIN_StatsReport();

    // frame duration in milliseconds: 1000 * den / num
    const int frame_ms = 1000 * cin.fps_den / cin.fps_num;

    // The audio device is heard later than we queue it, so the picture can run
    // slightly ahead of the sound. How much depends on the sound hardware, so
    // it is a tunable rather than a constant: cl_hd_cinematics_delay holds the
    // video back by that many milliseconds. Only applies to .ogv playback.
    int av_delay = 0;
    if (OGV_IsActive())
    {
        av_delay = (int)Cvar_VariableValue("cl_hd_cinematics_delay");
        av_delay = av_delay < 0 ? 0 : (av_delay > 2000 ? 2000 : av_delay);
    }

    /* Any rebase of start_time has to subtract av_delay, because the frame number
       is computed with it subtracted. Leaving it out - which is what this used to
       do - makes the recomputed frame number come out av_delay's worth of frames
       LOWER than the frame we are actually on, so playback then stalls for the
       whole of cl_hd_cinematics_delay before the next frame is drawn. At the
       shipped default of 350 ms that added a third of a second of frozen picture
       to every hitch, and to every unpause. */
#define CIN_REBASE_START_TIME() \
    (cin.start_time = cls.realtime - av_delay - cin.frame_index * frame_ms)

    if (cls.key_dest != KEY_GAME)
    {
        // pause if menu or console is up
        cin_stats.paused++;
        CIN_REBASE_START_TIME();

        S_UnqueueRawSamples();

        return;
    }

    // keep the audio queue fed regardless of whether a new video frame is due,
    // otherwise the sound starves between frames
    if (OGV_IsActive())
    {
        OGV_PumpAudio();
        OGV_SyncToAudio();
    }

    frame = (int)((int64_t)(cls.realtime - cin.start_time - av_delay) * cin.fps_num
                  / (1000 * cin.fps_den));
    cin_stats.last_frame = frame;
    cin_stats.last_clock_ms = cls.realtime - cin.start_time - av_delay;

    if (frame <= cin.frame_index)
    {
        /* Nothing is due yet, which is normal - but if it stays that way the video
           has stopped. Anything that pins the clock produces exactly this, so rather
           than trust that every cause has been found, force the picture on. */
        if (cls.realtime - cin.last_present_time < CIN_STALL_WATCHDOG_MS)
            return;

        cin_stats.stalls++;
        CIN_REBASE_START_TIME();
    }

    if (frame > cin.frame_index + 1)
    {
        /* We are behind. This used to rebase start_time and then decode a single
           frame, which does not catch up at all - it just declares the later time
           to be correct. The audio is paced by queue backpressure, so it keeps
           running at real time regardless, and the picture slid into permanent slow
           motion, drifting further from the sound with every hitch. OGV_SyncToAudio
           then slewed start_time back the other way and the two fought. That is what
           turned a momentary stall into sustained lag.

           A frame can instead be decoded and discarded, which skips the colour
           conversion and the texture upload - the expensive part by a wide margin.
           So absorb a bounded slice of the backlog here and leave the clock alone.
           Whatever is left is still visible on the next client frame and gets
           skipped then, so a hitch clears over a few frames instead of never, and
           the video timeline is never falsified. The bound is what stops a large
           backlog from becoming one enormous frame. */
        const int behind = frame - cin.frame_index - 1;

        if (OGV_IsActive() && behind <= CIN_MAX_CATCHUP_BACKLOG
            && Cvar_VariableValue("cl_hd_cinematics_catchup") != 0)
        {
            int skip = min(behind, CIN_MAX_CATCHUP_FRAMES);

            while (skip-- > 0 && OGV_SkipNextFrame())
                ;
        }
        else
        {
            /* .cin has no cheap skip, and a backlog this large means the client was
               not running at all - minimised, or stalled on a load - rather than
               merely slow. Decoding through it would be pointless work. */
            CIN_REBASE_START_TIME();
        }
    }

#undef CIN_REBASE_START_TIME

    R_UnregisterImage(cl.image_precache[0]);
    cl.image_precache[0] = OGV_IsActive() ? OGV_ReadNextFrame() : SCR_ReadNextFrame();

    cin.last_present_time = cls.realtime;

    if (!cl.image_precache[0])
    {
        SCR_FinishCinematic();
        cin.start_time = 1;	// hack to get the black screen behind loading
        SCR_BeginLoadingPlaque();
        cin.start_time = 0;
        return;
    }

    const uint64_t run_us = Sys_Microseconds() - run_t0;
    if (run_us > cin_stats.worst_us)
        cin_stats.worst_us = run_us;
}

/*
===============================================================================

OGG THEORA + VORBIS  -  the rerelease's remastered cutscenes

1920x1080 @ 30fps Theora video with 48kHz stereo Vorbis audio. These are
streamed with plain stdio rather than through the FS: they are 100-320 MB each,
they are never inside a pak, and libogg wants to own its own read buffer.

===============================================================================
*/

typedef struct
{
    bool                active;
    FILE                *file;

    ogg_sync_state      sync;
    ogg_stream_state    v_stream;       // theora
    ogg_stream_state    a_stream;       // vorbis
    bool                have_video;
    bool                have_audio;

    th_info             ti;
    th_comment          tc;
    th_dec_ctx          *td;

    vorbis_info         vi;
    vorbis_comment      vc;
    vorbis_dsp_state    vd;
    vorbis_block        vb;
    bool                audio_ready;

    int                 width;          // cropped picture, not the coded frame
    int                 height;
    int                 pic_x;
    int                 pic_y;

    // kept for A/V diagnostics: compare frames*1000/fps against
    // audio_samples*1000/rate to see the two clocks drift apart
    int                 audio_samples;
    int                 start_realtime; // cin.start_time is cleared before shutdown
    double              last_heard;     // audio content position at the previous sync

    bool                eof;
} ogv_t;

static ogv_t ogv;

static void CIN_StatsReport(void)
{
    if (!CIN_StatsEnabled())
        return;

    if (!cin_stats.window_start)
        cin_stats.window_start = cls.realtime;

    const int elapsed = cls.realtime - cin_stats.window_start;
    if (elapsed < 1000)
        return;

    /* Where the two content timelines actually are, which is the only honest read
       on sync - see the note on OGV_SyncToAudio. */
    const int video_ms = cin.frame_index * 1000 * cin.fps_den / cin.fps_num;
    const int audio_ms = (ogv.have_audio && ogv.vi.rate > 0)
        ? (int)((double)ogv.audio_samples * 1000.0 / (double)ogv.vi.rate
                - S_GetRawStreamLatency() * 1000.0)
        : video_ms;

    Com_Printf("cin: %d shown, %d skipped, %d paused of %d calls (active %d) in %d ms | "
               "decode %.1f ms/f, convert %.1f ms/f, worst %.1f ms | a/v %+d ms | "
               "want %d have %d clock %d lat %.0f ms samples %d eof %d stalls %d\n",
               cin_stats.presented, cin_stats.skipped, cin_stats.paused,
               cin_stats.calls, (int)cls.active, elapsed,
               cin_stats.presented ? cin_stats.decode_us / 1000.0 / cin_stats.presented : 0.0,
               cin_stats.presented ? cin_stats.convert_us / 1000.0 / cin_stats.presented : 0.0,
               cin_stats.worst_us / 1000.0,
               audio_ms - video_ms,
               cin_stats.last_frame, cin.frame_index, cin_stats.last_clock_ms,
               S_GetRawStreamLatency() * 1000.0, ogv.audio_samples, (int)ogv.eof,
               cin_stats.stalls);

    memset(&cin_stats, 0, sizeof(cin_stats));
    cin_stats.window_start = cls.realtime;
}

#define OGV_READ_CHUNK      262144        // bytes handed to libogg per read
#define OGV_STDIO_BUFFER    (1 << 20)     // stdio read-ahead buffer on the .ogv
#define OGV_AUDIO_CHUNK     1024    // samples per S_RawSamples call
#define OGV_MAX_CHANNELS    8

static int16_t ogv_audio_buf[OGV_AUDIO_CHUNK * OGV_MAX_CHANNELS];

static bool OGV_IsActive(void)
{
    return ogv.active;
}

// clamp() in shared.h assigns to its first argument, so it cannot take the
// const results of the colour conversion
static inline int OGV_Clip255(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

static int OGV_BufferData(void)
{
    char *buf = ogg_sync_buffer(&ogv.sync, OGV_READ_CHUNK);
    int  n;

    if (!buf)
        return 0;

    n = (int)fread(buf, 1, OGV_READ_CHUNK, ogv.file);
    ogg_sync_wrote(&ogv.sync, n);
    return n;
}

static void OGV_RoutePage(ogg_page *og)
{
    int serial = ogg_page_serialno(og);

    if (ogv.have_video && serial == ogv.v_stream.serialno)
        ogg_stream_pagein(&ogv.v_stream, og);
    else if (ogv.have_audio && serial == ogv.a_stream.serialno)
        ogg_stream_pagein(&ogv.a_stream, og);
}

// pulls exactly one more page into its stream. false means end of file.
static bool OGV_PumpPage(void)
{
    ogg_page og;

    while (ogg_sync_pageout(&ogv.sync, &og) <= 0)
    {
        if (OGV_BufferData() == 0)
        {
            ogv.eof = true;
            return false;
        }
    }

    OGV_RoutePage(&og);
    return true;
}

static void OGV_Shutdown(void)
{
    if (!ogv.active)
        return;

    if (ogv.start_realtime && cin.frame_index)
    {
        int elapsed = cls.realtime - ogv.start_realtime;
        int starts = 0, min_queued = 0;

        S_GetRawStreamStats(&starts, &min_queued, false);

        // starts > 1 means the audio ran dry: every restart inserts a gap and
        // leaves the sound permanently behind the picture
        if (elapsed > 0)
            Com_DPrintf("OGV: %d frames in %d ms = %.1f fps (target %.1f), "
                       "%d audio samples, %d audio starts, min queue %d\n",
                       cin.frame_index, elapsed,
                       cin.frame_index * 1000.0 / elapsed,
                       (double)cin.fps_num / cin.fps_den,
                       ogv.audio_samples, starts, min_queued);
    }

    if (ogv.td)
        th_decode_free(ogv.td);

    if (ogv.have_video)
    {
        ogg_stream_clear(&ogv.v_stream);
        th_info_clear(&ogv.ti);
        th_comment_clear(&ogv.tc);
    }

    if (ogv.have_audio)
    {
        if (ogv.audio_ready)
        {
            vorbis_block_clear(&ogv.vb);
            vorbis_dsp_clear(&ogv.vd);
        }
        ogg_stream_clear(&ogv.a_stream);
        vorbis_comment_clear(&ogv.vc);
        vorbis_info_clear(&ogv.vi);
    }

    ogg_sync_clear(&ogv.sync);

    if (ogv.file)
        fclose(ogv.file);

    memset(&ogv, 0, sizeof(ogv));
}

/*
==================
OGV_Open

Demuxes the BOS pages to find the two streams, reads the three header packets
each codec needs, and allocates the decoders. Returns false and cleans up after
itself on any malformed file, so the caller can fall back to the .cin.
==================
*/
static bool OGV_Open(const char *path)
{
    th_setup_info   *ts = NULL;
    ogg_page        og;
    ogg_packet      op;
    int             video_hdrs = 0, audio_hdrs = 0;
    bool            bos_done = false;

    memset(&ogv, 0, sizeof(ogv));

    ogv.file = fopen(path, "rb");
    if (!ogv.file)
    {
        Com_WPrintf("Couldn't open remastered cinematic \"%s\".\n", path);
        return false;
    }

    /* These are 100-320 MB files streamed off whatever drive the retail install
       lives on, which is often not the fast one. The default stdio buffer is a few
       KB, so give it a megabyte: it costs nothing, cuts the read syscalls by an
       order of magnitude and gives the OS a far better read-ahead hint. */
    setvbuf(ogv.file, NULL, _IOFBF, OGV_STDIO_BUFFER);

    ogv.active = true;
    ogv.start_realtime = cls.realtime;
    S_GetRawStreamStats(NULL, NULL, true);
    ogg_sync_init(&ogv.sync);
    th_info_init(&ogv.ti);
    th_comment_init(&ogv.tc);
    vorbis_info_init(&ogv.vi);
    vorbis_comment_init(&ogv.vc);

    // the BOS pages, one per stream, announce what is in the file
    while (!bos_done)
    {
        if (OGV_BufferData() == 0)
            break;

        while (ogg_sync_pageout(&ogv.sync, &og) > 0)
        {
            ogg_stream_state test;

            if (!ogg_page_bos(&og))
            {
                // first non-BOS page: the announcements are over, and this page
                // is already real stream data
                OGV_RoutePage(&og);
                bos_done = true;
                break;
            }

            ogg_stream_init(&test, ogg_page_serialno(&og));
            ogg_stream_pagein(&test, &og);

            if (ogg_stream_packetout(&test, &op) != 1)
            {
                ogg_stream_clear(&test);
                continue;
            }

            if (!ogv.have_video && th_decode_headerin(&ogv.ti, &ogv.tc, &ts, &op) >= 0)
            {
                ogv.v_stream = test;
                ogv.have_video = true;
                video_hdrs = 1;
            }
            else if (!ogv.have_audio && vorbis_synthesis_headerin(&ogv.vi, &ogv.vc, &op) >= 0)
            {
                ogv.a_stream = test;
                ogv.have_audio = true;
                audio_hdrs = 1;
            }
            else
            {
                // some other stream (skeleton, subtitles); ignore it
                ogg_stream_clear(&test);
            }
        }
    }

    if (!ogv.have_video)
    {
        Com_WPrintf("\"%s\" has no Theora stream.\n", path);
        goto fail;
    }

    // the remaining two header packets for each codec
    while ((video_hdrs < 3) || (ogv.have_audio && audio_hdrs < 3))
    {
        while (video_hdrs < 3 && ogg_stream_packetout(&ogv.v_stream, &op) > 0)
        {
            if (th_decode_headerin(&ogv.ti, &ogv.tc, &ts, &op) < 0)
            {
                Com_WPrintf("\"%s\" has a corrupt Theora header.\n", path);
                goto fail;
            }
            video_hdrs++;
        }

        while (ogv.have_audio && audio_hdrs < 3 &&
               ogg_stream_packetout(&ogv.a_stream, &op) > 0)
        {
            if (vorbis_synthesis_headerin(&ogv.vi, &ogv.vc, &op) < 0)
            {
                // bad audio is survivable - play it silent rather than not at all
                Com_WPrintf("\"%s\" has a corrupt Vorbis header; playing silent.\n", path);
                ogv.have_audio = false;
                break;
            }
            audio_hdrs++;
        }

        if ((video_hdrs < 3) || (ogv.have_audio && audio_hdrs < 3))
        {
            if (!OGV_PumpPage())
            {
                Com_WPrintf("\"%s\" ended inside its headers.\n", path);
                goto fail;
            }
        }
    }

    ogv.td = th_decode_alloc(&ogv.ti, ts);
    th_setup_free(ts);
    ts = NULL;

    if (!ogv.td)
    {
        Com_WPrintf("Couldn't allocate a Theora decoder for \"%s\".\n", path);
        goto fail;
    }

    // pic_y is exposed from the TOP here: libtheora already inverted the
    // stream's bottom-relative value (see decinfo.c). Crop from the top.
    ogv.width  = ogv.ti.pic_width;
    ogv.height = ogv.ti.pic_height;
    ogv.pic_x  = ogv.ti.pic_x;
    ogv.pic_y  = ogv.ti.pic_y;

    if (ogv.have_audio)
    {
        vorbis_synthesis_init(&ogv.vd, &ogv.vi);
        vorbis_block_init(&ogv.vd, &ogv.vb);
        ogv.audio_ready = true;
    }

    Com_DPrintf("Theora %dx%d @ %u/%u fps, audio %ld Hz %d ch\n",
                ogv.width, ogv.height,
                ogv.ti.fps_numerator, ogv.ti.fps_denominator,
                ogv.have_audio ? ogv.vi.rate : 0,
                ogv.have_audio ? ogv.vi.channels : 0);

    return true;

fail:
    if (ts)
        th_setup_free(ts);
    OGV_Shutdown();
    return false;
}

/*
==================
OGV_PumpAudio

Feeds decoded Vorbis into the raw sample queue, stopping once the queue is deep
enough. Same backpressure test the music streamer uses (see sound/ogg.c) - it
is what keeps this from decoding the whole track in one frame.
==================
*/
static void OGV_PumpAudio(void)
{
    ogg_packet  op;
    float       **pcm;
    int         samples;

    if (!ogv.have_audio || !ogv.audio_ready)
        return;

    const int ch = min(ogv.vi.channels, OGV_MAX_CHANNELS);

    while (S_NeedRawSamples())
    {
        // drain whatever the decoder is already holding
        while ((samples = vorbis_synthesis_pcmout(&ogv.vd, &pcm)) > 0)
        {
            const int count = min(samples, OGV_AUDIO_CHUNK);

            for (int i = 0; i < count; i++)
            {
                for (int c = 0; c < ch; c++)
                {
                    int v = (int)(pcm[c][i] * 32767.0f);

                    ogv_audio_buf[i * ch + c] =
                        (int16_t)(v < -32768 ? -32768 : (v > 32767 ? 32767 : v));
                }
            }

            // width is 2 (16-bit), which is not the same thing as the channel
            // count - see the note in sound/ogg.c's call
            S_RawSamples(count, ogv.vi.rate, 2, ch, (byte *)ogv_audio_buf, 1.0f);
            vorbis_synthesis_read(&ogv.vd, count);
            ogv.audio_samples += count;

            if (!S_NeedRawSamples())
                return;
        }

        // decoder is empty; hand it another packet
        if (ogg_stream_packetout(&ogv.a_stream, &op) > 0)
        {
            if (vorbis_synthesis(&ogv.vb, &op) == 0)
                vorbis_synthesis_blockin(&ogv.vd, &ogv.vb);
            continue;
        }

        if (!OGV_PumpPage())
            return;     // end of file
    }
}

/*
==================
OGV_SyncToAudio

Video is paced off cls.realtime, but the audio device is the real clock. What
is being heard right now is everything submitted minus whatever is still
queued, so comparing that against the video's own timeline exposes both a
constant offset (device latency, which is what makes the video look slightly
ahead) and any slow drift between the two clocks.

Rather than snap - which would visibly jerk - this slews cin.start_time a
fraction of the error each frame, so the correction is invisible.
==================
*/
static void OGV_SyncToAudio(void)
{
    if (!ogv.have_audio || !ogv.audio_samples || ogv.vi.rate <= 0)
        return;     // nothing to sync to; cls.realtime stands

    double heard = (double)ogv.audio_samples / (double)ogv.vi.rate
                   - S_GetRawStreamLatency();

    if (heard <= 0.0)
        return;     // still priming, nothing audible has played yet

    /* The audio is only a usable clock while it is actually advancing. When the
       file runs out - or any time the stream stalls - "heard" stops moving while
       cls.realtime does not, so the error below grows positive and the slew drags
       start_time forward in lockstep with realtime. The video clock then stops
       advancing at all and the picture freezes for good.

       That is not hypothetical, it is what happened at the end of every .ogv:
       measured on eou1_, start_time locked to realtime with the video one frame
       from the end and sat there indefinitely, 0 frames shown per second against
       62 client frames. Because the last frame was never requested,
       OGV_ReadNextFrame never reached the end of the stream, so
       SCR_FinishCinematic never ran and "nextserver" was never sent - leaving the
       cutscene hanging on its final frame until the player pressed a key, which
       is the only other thing that ends one (keys.c:717).

       This is not an attempt to improve A/V sync, which this function cannot do
       (see the note above); it is about not letting it stop playback. */
    if (ogv.eof || heard <= ogv.last_heard)
    {
        ogv.last_heard = heard;
        return;
    }

    ogv.last_heard = heard;

    const int implied_start = cls.realtime - (int)(heard * 1000.0);
    const int error = implied_start - cin.start_time;

    // sub-frame noise is not worth chasing, and a huge error means something
    // exceptional happened (a stall, a skip, the queue being flushed) - a slew
    // is the wrong response to that
    if (abs(error) < 8 || abs(error) > 2000)
        return;

    cin.start_time += error / 8;
}

/*
==================
OGV_ReadNextFrame

Decodes one Theora frame, converts the cropped picture from YCbCr to RGBA and
hands it back as an image handle, matching what the .cin path returns. 0 means
the video is over.
==================
*/
static bool OGV_DecodeNextFrame(void)
{
    ogg_packet      op;
    ogg_int64_t     granulepos = -1;
    const uint64_t  t0 = Sys_Microseconds();
    bool            ok = false;

    // find the next video packet, reading more of the file as needed
    for (;;)
    {
        if (ogg_stream_packetout(&ogv.v_stream, &op) > 0)
        {
            if (th_decode_packetin(ogv.td, &op, &granulepos) == 0)
            {
                ok = true;
                break;
            }
            continue;   // dropped/duplicate packet, keep looking
        }

        if (!OGV_PumpPage())
            break;      // end of file
    }

    cin_stats.decode_us += Sys_Microseconds() - t0;
    return ok;
}

/*
==================
OGV_SkipNextFrame

Decodes a frame and throws it away. Theora frames reference each other, so a
frame that is not going to be shown still has to be decoded - but the decode is
the cheap half. The colour conversion and the texture upload, which are what
this skips, are several times more expensive.

This is what lets SCR_RunCinematic catch up after a hitch instead of sliding
into slow motion; see the comment there.
==================
*/
static bool OGV_SkipNextFrame(void)
{
    if (!OGV_DecodeNextFrame())
        return false;

    cin.frame_index++;
    cin_stats.skipped++;
    return true;
}

static qhandle_t OGV_ReadNextFrame(void)
{
    th_ycbcr_buffer ycbcr;

    if (!OGV_DecodeNextFrame())
        return 0;

    if (th_decode_ycbcr_out(ogv.td, ycbcr) != 0)
        return 0;

    // 4:2:0 and 4:2:2 halve chroma horizontally; only 4:2:0 halves it
    // vertically. 4:4:4 does neither.
    const int cshift_x = (ogv.ti.pixel_fmt == TH_PF_444) ? 0 : 1;
    const int cshift_y = (ogv.ti.pixel_fmt == TH_PF_420) ? 1 : 0;

    const int w = ogv.width;
    const int h = ogv.height;
    const uint64_t convert_t0 = Sys_Microseconds();

    uint32_t *rgba = Z_Malloc(w * h * 4);

    /* CHROMA IS INTERPOLATED, NOT REPEATED.

       The rerelease's own player (KEX, progs/yuvMovieDisplay.shader in
       Q2Game.kpf) uploads Y, Cb and Cr as three textures and converts per
       screen pixel, so its chroma is bilinear-filtered from the half-size
       planes. Repeating each chroma sample over its 2x2 luma block, as this
       did, stair-steps every coloured edge in 2-pixel blocks - 4 at 4K - which
       reads as blockiness the official game does not have. Its matrix is the
       same BT.601 studio-swing one used below, so this is the only difference
       in the picture itself.

       Theora sites 4:2:0 chroma at the centre of each 2x2 block, so luma
       column 2i sits a quarter sample left of chroma i and 2i+1 a quarter
       right: the taps are 3:1 with the neighbour on that side, the same both
       ways. Done at x16 fixed point, so the extra chroma precision reaches
       the matrix instead of being rounded away first.

       ~1.3 ms more than the repeated version on a 1080p frame (6.0 vs 4.6 ms,
       measured offline on ntro.ogv). "cl_hd_cinematics_chroma 0" restores the
       old repeat for comparison. */
    const bool lerp_chroma = Cvar_VariableValue("cl_hd_cinematics_chroma") != 0;
    const int cw = ycbcr[1].width;
    const int ch = ycbcr[1].height;
    int *row_u = Z_Malloc(cw * 2 * sizeof(int));
    int *row_v = row_u + cw;

    for (int y = 0; y < h; y++)
    {
        const int sy = y + ogv.pic_y;
        const byte *Y = ycbcr[0].data + (ptrdiff_t)sy * ycbcr[0].stride;
        uint32_t *out = rgba + (ptrdiff_t)y * w;

        // this row's chroma at x4 scale, blended vertically first
        {
            const int near_y = sy >> cshift_y;
            int far_y = near_y;

            if (cshift_y && lerp_chroma)
                far_y = max(0, min(ch - 1, near_y + ((sy & 1) ? 1 : -1)));

            const byte *Un = ycbcr[1].data + (ptrdiff_t)near_y * ycbcr[1].stride;
            const byte *Uf = ycbcr[1].data + (ptrdiff_t)far_y * ycbcr[1].stride;
            const byte *Vn = ycbcr[2].data + (ptrdiff_t)near_y * ycbcr[2].stride;
            const byte *Vf = ycbcr[2].data + (ptrdiff_t)far_y * ycbcr[2].stride;

            for (int i = 0; i < cw; i++)
            {
                row_u[i] = 3 * Un[i] + Uf[i];
                row_v[i] = 3 * Vn[i] + Vf[i];
            }
        }

        for (int x = 0; x < w; x++)
        {
            const int sx = x + ogv.pic_x;
            const int near_x = sx >> cshift_x;
            int far_x = near_x;

            if (cshift_x && lerp_chroma)
                far_x = max(0, min(cw - 1, near_x + ((sx & 1) ? 1 : -1)));

            // BT.601 studio swing, the Theora default; chroma at x16 scale
            const int yy = (Y[sx] - 16) * (298 * 16);
            const int uu = 3 * row_u[near_x] + row_u[far_x] - 128 * 16;
            const int vv = 3 * row_v[near_x] + row_v[far_x] - 128 * 16;

            const int r = (yy + 409 * vv + 2048) >> 12;
            const int g = (yy - 100 * uu - 208 * vv + 2048) >> 12;
            const int b = (yy + 516 * uu + 2048) >> 12;

            out[x] = MakeColor(OGV_Clip255(r), OGV_Clip255(g), OGV_Clip255(b), 255);
        }
    }

    Z_Free(row_u);

    cin_stats.convert_us += Sys_Microseconds() - convert_t0;
    cin_stats.presented++;

    cin.frame_index++;

    const char *image_name = va("%s[%d]", cin.file_name, cin.frame_index);
    /* IF_NO_MIPMAPS: this image is drawn 1:1 and thrown away next frame, so the 11
       level mip chain the texture uploader would otherwise build for it is 10
       vkCmdBlitImage plus 20 barriers of pure waste, every frame, plus a third
       again as much device memory to allocate and free. Set
       "cl_hd_cinematics_mipmaps 1" to get the old behaviour back for comparison. */
    imageflags_t flags = IF_SRGB | IF_VIDEO;
    if (Cvar_VariableValue("cl_hd_cinematics_mipmaps") == 0)
        flags |= IF_NO_MIPMAPS;

    return R_RegisterRawImage(image_name, w, h, (byte *)rgba, IT_SPRITE, flags);
}

// the game directory the remastered cutscenes are shipped in
#define REMASTER_GAME   "rerelease"

/*
==================
SCR_ResolveRemasteredCinematic

The rerelease ships its cutscenes as 1080p30 Ogg Theora + Vorbis in
video/<name>.ogv, under exactly the same base names as the classic .cin files.
At 2.7 GB the set never lives in a pak and is normally a junction to the retail
install, so these are opened by absolute path instead of through the search
paths - FS_OpenFile is search path scoped and guards traversal.

Looks in the active game directory first, then in the port's own rerelease/
directory, so the remastered videos also play in the classic campaign where
rerelease/ is not on the search path at all.

Returns false if cl_hd_cinematics is off or no .ogv exists, and the caller then
falls back to the original .cin. That is also what makes idlog/logo work with
no special casing: the rerelease has no .ogv for either.
==================
*/
static bool SCR_ResolveRemasteredCinematic(const char *name, char *path, size_t size)
{
    char        base[MAX_QPATH];
    const char  *game;

    if (!Cvar_VariableValue("cl_hd_cinematics"))
        return false;

    if (COM_StripExtension(base, name, sizeof(base)) >= sizeof(base))
        return false;

    game = fs_game->string[0] ? fs_game->string : BASEGAME;

    if (Q_snprintf(path, size, "%s/%s/video/%s.ogv",
                   sys_basedir->string, game, base) < size
        && os_access(path, F_OK) == 0)
        return true;

    // The remaster keeps them one level down, in rerelease/baseq2/video/, next
    // to its pak0.pak. Someone who copies their rerelease folder across
    // verbatim - which is what the readme tells them to do - has no video/ at
    // the top at all, and every cutscene silently fell back to the 1997 .cin.
    if (Q_snprintf(path, size, "%s/%s/"BASEGAME"/video/%s.ogv",
                   sys_basedir->string, game, base) < size
        && os_access(path, F_OK) == 0)
        return true;

    // let the classic campaign use the remastered videos too
    if (strcmp(game, REMASTER_GAME)) {
        if (Q_snprintf(path, size, "%s/"REMASTER_GAME"/video/%s.ogv",
                       sys_basedir->string, base) < size
            && os_access(path, F_OK) == 0)
            return true;

        if (Q_snprintf(path, size, "%s/"REMASTER_GAME"/"BASEGAME"/video/%s.ogv",
                       sys_basedir->string, base) < size
            && os_access(path, F_OK) == 0)
            return true;
    }

    return false;
}

/*
==================
SCR_SkipCinematic

A cinematic that never started, handed off exactly the way a finished one is.

The loading plaque is why this exists rather than a bare SCR_FinishCinematic
call.  SV_SpawnServer raises the plaque for every map command, "map idlog.cin"
included, and only the started: path at the bottom of SCR_PlayCinematic ever
took it back down.  A cinematic that could not be opened - not installed, or
cl_cinematics 0, or a file that will not read - therefore returned with
cls.disable_screen still set, and SCR_UpdateScreen draws NOTHING AT ALL while
that is set: no menu, no console, and no sign of whatever "nextserver" went on
to start underneath it, for the two minutes it takes the plaque to time out.
That is what the attract loop looks like on an install with no
video/idlog.cin, and it is indistinguishable from a hang.
==================
*/
static void SCR_SkipCinematic(void)
{
    SCR_FinishCinematic();      // hand over to "nextserver" as usual
    SCR_EndLoadingPlaque();     // nothing is loading, so nothing may hide the screen
    Con_Close(false);
}

/*
==================
SCR_PlayCinematic

==================
*/
void SCR_PlayCinematic(const char *name)
{
    int		width, height;
    int		old_khz;

    // make sure CD isn't playing music
    OGG_Stop();

    CIN_RoQ_Stop();     // a .roq one still up

    cin.s_khz_original = 0;

    cin.frame_index = 0;
    cin.start_time = 0;
    cin.last_present_time = cls.realtime;

    if (!COM_CompareExtension(name, ".pcx"))
    {
        cl.image_precache[0] = R_RegisterPic2(name);
        if (!cl.image_precache[0]) {
            SCR_SkipCinematic();
            return;
        }
    }
    else if (!COM_CompareExtension(name, ".cin"))
    {
        if (!Cvar_VariableValue("cl_cinematics"))
        {
            SCR_SkipCinematic();
            return;
        }

        // prefer the rerelease's remastered .ogv, and fall back to the
        // original .cin if there isn't one or it won't open
        char ogv_path[MAX_OSPATH];
        if (SCR_ResolveRemasteredCinematic(name, ogv_path, sizeof(ogv_path))
            && OGV_Open(ogv_path))
        {
            Q_strlcpy(cin.file_name, name, sizeof(cin.file_name));

            cin.width  = ogv.width;
            cin.height = ogv.height;
            cin.fps_num = ogv.ti.fps_numerator;
            cin.fps_den = ogv.ti.fps_denominator;

            if (cin.fps_num <= 0 || cin.fps_den <= 0)
            {
                // a zero rate would divide by zero in SCR_RunCinematic
                Com_WPrintf("\"%s\" declares a %d/%d frame rate; assuming 30.\n",
                            name, cin.fps_num, cin.fps_den);
                cin.fps_num = 30;
                cin.fps_den = 1;
            }

            cin.frame_index = 0;
            cl.image_precache[0] = OGV_ReadNextFrame();

            if (cl.image_precache[0])
            {
                OGV_PumpAudio();
                cin.start_time = cls.realtime;
                cin.last_present_time = cls.realtime;
                Com_Printf("cin: %s, %dx%d @ %d/%d fps\n", ogv_path,
                           cin.width, cin.height, cin.fps_num, cin.fps_den);
                goto started;
            }

            // decoded nothing: give up on the .ogv and use the .cin
            Com_WPrintf("\"%s\" decoded no frames; using the original.\n", ogv_path);
            OGV_Shutdown();
            cin.frame_index = 0;
        }

        cin.fps_num = 14;   // .cin is always 14 fps
        cin.fps_den = 1;

        Q_snprintf(cin.file_name, sizeof(cin.file_name), "video/%s", name);

        FS_OpenFile(cin.file_name, &cin.file, FS_MODE_READ);
        if (!cin.file)
        {
            /* Quake II 64 changes level through "n64/n64l<N>t.cin+q64/<next>".
               No such videos exist - the rerelease ships none and plays
               nothing there either - so these are the expected way through,
               not a missing install, and get no warning between every level. */
            if (!Q_strncasecmp(name, "n64/", 4))
                Com_DPrintf("Cinematic \"%s\" is a Quake II 64 transition; skipping.\n", name);
            else
                Com_WPrintf("Cinematic \"%s\" not found. Skipping.\n", name);
            SCR_SkipCinematic();
            return;
        }

        FS_Read(&width, 4, cin.file);
        FS_Read(&height, 4, cin.file);
        cin.width = LittleLong(width);
        cin.height = LittleLong(height);

        FS_Read(&cin.s_rate, 4, cin.file);
        cin.s_rate = LittleLong(cin.s_rate);
        FS_Read(&cin.s_width, 4, cin.file);
        cin.s_width = LittleLong(cin.s_width);
        FS_Read(&cin.s_channels, 4, cin.file);
        cin.s_channels = LittleLong(cin.s_channels);

        Huff1TableInit();

        cin.palette_active = false;

        // switch to 22 khz sound if necessary
        old_khz = Cvar_VariableValue("s_khz");
        if (old_khz != cin.s_rate / 1000 && s_started == SS_DMA)
        {
            cin.s_khz_original = old_khz;
            Cvar_Set("s_khz", va("%d", cin.s_rate / 1000));
        }

        cin.frame_index = 0;
        cl.image_precache[0] = SCR_ReadNextFrame();
        cin.start_time = cls.realtime;
    }
    else if (!COM_CompareExtension(name, ".roq"))
    {
        // a path as the filesystem takes it (CIN_D3_LOGO above)
        const bool d3_logo = !Q_stricmp(name, CIN_D3_LOGO);

        if (!Cvar_VariableValue("cl_cinematics") || !RoQ_Open(name, !d3_logo))
        {
            SCR_SkipCinematic();
            return;
        }
        cin_roq.active = true;
        if (d3_logo)
        {
            cin_roq.end_ms = CIN_D3_LOGO_MS;
            cin_roq.frames = OGG_DecodeFile(CIN_D3_LOGO_SOUND, &cin_roq.pcm,
                                            &cin_roq.channels, &cin_roq.rate);
            if (!cin_roq.frames)
                Com_WPrintf("Cinematic \"%s\": no %s, playing it silent.\n", name, CIN_D3_LOGO_SOUND);
        }

        S_UnqueueRawSamples();
        if (!RoQ_Update() || !(cl.image_precache[0] = RoQ_Image(&cin.width, &cin.height)))
        {
            Com_WPrintf("Cinematic \"%s\" decoded no frames. Skipping.\n", name);
            SCR_SkipCinematic();
            return;
        }
        CIN_RoQ_Feed();

        Q_strlcpy(cin.file_name, name, sizeof(cin.file_name));
        cin.fps_num = 30;   // (unused: roq.c keeps its own clock)
        cin.fps_den = 1;
        cin.start_time = cls.realtime;
        Com_DPrintf("cin: %s, %dx%d\n", name, cin.width, cin.height);
    }
    else
    {
        SCR_SkipCinematic();
        return;
    }

started:
    cls.state = ca_cinematic;

    SCR_EndLoadingPlaque();     // get rid of loading plaque
    Con_Close(false);          // get rid of connection screen
}
