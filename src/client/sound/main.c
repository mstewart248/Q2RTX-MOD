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
// snd_main.c -- common sound functions

#include "sound.h"
#include "client/sound/vorbis.h"

// =======================================================================
// Internal sound data & structures
// =======================================================================

int         s_registration_sequence;

channel_t   channels[MAX_CHANNELS];
int         s_numchannels;

sndstarted_t s_started;
bool        s_active;

vec3_t      listener_origin;
vec3_t      listener_forward;
vec3_t      listener_right;
vec3_t      listener_up;
int         listener_entnum;

bool        s_registering;

int         paintedtime;    // sample PAIRS

// during registration it is possible to have more sounds
// than could actually be referenced during gameplay,
// because we don't want to free anything until we are
// sure we won't need it.
#define     MAX_SFX     (MAX_SOUNDS*2)
static sfx_t        known_sfx[MAX_SFX];
static int          num_sfx;

#define     MAX_PLAYSOUNDS  128
playsound_t s_playsounds[MAX_PLAYSOUNDS];
playsound_t s_freeplays;
playsound_t s_pendingplays;

cvar_t      *s_volume;
cvar_t      *s_ambient;
cvar_t      *s_falloff;
static cvar_t   *s_falloff_dist;
static cvar_t   *s_falloff_ambient;
#if USE_DEBUG
cvar_t      *s_show;
#endif

/*
s_voice_stats - who has the MAX_CHANNELS voices (2026-11-07, Matt: "the audio is
cutting out at weird times"). With every voice busy, S_PickChannel takes the one
nearest its end, and a sound cut short is heard as audio cutting out; under
s_falloff 1 the loops hold all but AL_LOOP_CHANNEL_RESERVE of them all the time.
1: once a second, the fewest voices free and the most held by loops, and how many
sounds lost their voice while still playing - loops, and one-shots with more than
250 ms still to go - or got none. 2: each such steal as well, by name.
*/
static cvar_t   *s_voice_stats;

/*
s_loops_yield 1 (live; 0 = before) - A SOUND TAKES A LOOP'S VOICE BEFORE ANOTHER
SOUND'S (Matt, 2026-12-03: "sounds were being cut off in quake2 again ... almost
like two sounds couldn't play at once"). Under s_falloff 1 the loops hold up to 24
of the 32 voices all the time (mguhub has more than that in earshot), which left
gameplay 8, and with those full a new sound took the voice nearest its end - most
often another gameplay sound still playing. Now, with no voice free, a sound takes
the voice of the quietest loop playing (OpenAL), unless some sound is in its last
250 ms anyway. The loop comes back, fading in, as soon as a voice frees up.
*/
static cvar_t   *s_loops_yield;
#define S_YIELD_LEFT_MSEC   250     // a sound this near its end goes before a loop does

static int      s_vs_steals, s_vs_loops, s_vs_cut, s_vs_drops;
static unsigned s_vs_time;      // cls.realtime of the last line
static int      s_vs_min_free = MAX_CHANNELS, s_vs_max_loops;
static struct {
    bool        set;
    bool        loop;
    int         entnum;
    int         left;
    char        name[MAX_QPATH];
} s_vs_stolen;

static cvar_t   *s_enable;
static cvar_t   *s_auto_focus;
static cvar_t   *s_swapstereo;

// =======================================================================
// Console functions
// =======================================================================

static void S_SoundInfo_f(void)
{
    if (!s_started) {
        Com_Printf("Sound system not started.\n");
        return;
    }

#if USE_OPENAL
    if (s_started == SS_OAL)
        AL_SoundInfo();
#endif

#if USE_SNDDMA
    if (s_started == SS_DMA)
        DMA_SoundInfo();
#endif
}

static void S_SoundList_f(void)
{
    int     i;
    sfx_t   *sfx;
    sfxcache_t  *sc;
    int     size, total;

    total = 0;
    for (sfx = known_sfx, i = 0; i < num_sfx; i++, sfx++) {
        if (!sfx->name[0])
            continue;
        sc = sfx->cache;
        if (sc) {
#if USE_OPENAL
            if (s_started == SS_OAL)
                size = sc->size;
            else
#endif
                size = sc->length * sc->width;
            total += size;
            if (sc->loopstart >= 0)
                Com_Printf("L");
            else
                Com_Printf(" ");
            Com_Printf("(%2db) %6i : %s\n", sc->width * 8,  size, sfx->name) ;
        } else {
            if (sfx->name[0] == '*')
                Com_Printf("  placeholder : %s\n", sfx->name);
            else
                Com_Printf("  not loaded  : %s (%s)\n",
                           sfx->name, Q_ErrorString(sfx->error));
        }
    }
    Com_Printf("Total resident: %i\n", total);
}

static const cmdreg_t c_sound[] = {
    { "stopsound", S_StopAllSounds },
    { "soundlist", S_SoundList_f },
    { "soundinfo", S_SoundInfo_f },

    { NULL }
};

// =======================================================================
// Init sound engine
// =======================================================================

static void s_auto_focus_changed(cvar_t *self)
{
    S_Activate();
}

/*
================
S_Init
================
*/
void S_Init(void)
{
    // how sound falls off with distance (S_Falloff): 0 as Quake II had it,
    // in a straight line to silence; 1 as real sound does, 1/r, in single
    // player. Before s_enable is looked at, as S_AttenuationRange asks
    // whether sound is on or not.
    s_falloff = Cvar_Get("s_falloff", "1", CVAR_ARCHIVE);
    // s_falloff 1: how far out a sound is at full volume, in units, before it
    // falls off as 1/r (S_FalloffRef); twice it is every sound 6 dB louder
    // at a distance
    s_falloff_dist = Cvar_Get("s_falloff_dist", "160", CVAR_ARCHIVE);
    // and the ambient sounds' - ATTN_STATIC, and every loop sound - as a
    // fraction of it: 0.5 is 6 dB under gunfire at any distance past it
    s_falloff_ambient = Cvar_Get("s_falloff_ambient", "0.5", CVAR_ARCHIVE);

    s_enable = Cvar_Get("s_enable", "2", CVAR_SOUND);
    if (s_enable->integer <= SS_NOT) {
        Com_Printf("Sound initialization disabled.\n");
        return;
    }

    Com_Printf("------- S_Init -------\n");

    s_volume = Cvar_Get("s_volume", "0.7", CVAR_ARCHIVE);
    s_ambient = Cvar_Get("s_ambient", "1", 0);
#if USE_DEBUG
    s_show = Cvar_Get("s_show", "0", 0);
#endif
    s_voice_stats = Cvar_Get("s_voice_stats", "0", 0);
    s_loops_yield = Cvar_Get("s_loops_yield", "1", 0);
    s_auto_focus = Cvar_Get("s_auto_focus", "0", 0);
    s_swapstereo = Cvar_Get("s_swapstereo", "0", 0);

    // start one of available sound engines
    s_started = SS_NOT;

#if USE_OPENAL
    if (s_started == SS_NOT && s_enable->integer >= SS_OAL && AL_Init())
        s_started = SS_OAL;
#endif

#if USE_SNDDMA
    if (s_started == SS_NOT && s_enable->integer >= SS_DMA && DMA_Init())
        s_started = SS_DMA;
#endif

    if (s_started == SS_NOT) {
        Com_EPrintf("Sound failed to initialize.\n");
        goto fail;
    }

    Cmd_Register(c_sound);

    // init playsound list
    // clear DMA buffer
    S_StopAllSounds();

    s_auto_focus->changed = s_auto_focus_changed;
    s_auto_focus_changed(s_auto_focus);

    num_sfx = 0;

    paintedtime = 0;

    s_registration_sequence = 1;
    
	OGG_Init();
	OGG_InitTrackList();
	OGG_RecoverState();

fail:
    Cvar_SetInteger(s_enable, s_started, FROM_CODE);
    Com_Printf("----------------------\n");
}


// =======================================================================
// Shutdown sound engine
// =======================================================================

static void S_FreeSound(sfx_t *sfx)
{
#if USE_OPENAL
    if (s_started == SS_OAL)
        AL_DeleteSfx(sfx);
#endif
    if (sfx->cache)
        Z_Free(sfx->cache);
    if (sfx->truename)
        Z_Free(sfx->truename);
    memset(sfx, 0, sizeof(*sfx));
}

void S_FreeAllSounds(void)
{
    int     i;
    sfx_t   *sfx;

    // free all sounds
    for (i = 0, sfx = known_sfx; i < num_sfx; i++, sfx++) {
        if (!sfx->name[0])
            continue;
        S_FreeSound(sfx);
    }

    num_sfx = 0;
}

void S_Shutdown(void)
{
    if (!s_started)
        return;

    S_StopAllSounds();
    S_FreeAllSounds();

	OGG_SaveState();
	OGG_Shutdown();

#if USE_OPENAL
    if (s_started == SS_OAL)
        AL_Shutdown();
#endif

#if USE_SNDDMA
    if (s_started == SS_DMA)
        DMA_Shutdown();
#endif

    s_started = SS_NOT;
    s_active = false;

    s_auto_focus->changed = NULL;

    Cmd_Deregister(c_sound);

    Z_LeakTest(TAG_SOUND);
}

void S_Activate(void)
{
    bool active;
    active_t level;

    if (!s_started)
        return;

    level = Cvar_ClampInteger(s_auto_focus, ACT_MINIMIZED, ACT_ACTIVATED);

    active = cls.active >= level;

    if (active == s_active)
        return;

    s_active = active;

    Com_DDDPrintf("%s: %d\n", __func__, s_active);

#if USE_OPENAL
    if (s_started == SS_OAL)
        S_StopAllSounds();
#endif

#if USE_SNDDMA
    if (s_started == SS_DMA)
        DMA_Activate();
#endif
}


// =======================================================================
// Load a sound
// =======================================================================

/*
==================
S_SfxForHandle
==================
*/
sfx_t *S_SfxForHandle(qhandle_t hSfx)
{
    if (!hSfx) {
        return NULL;
    }

    if (hSfx < 1 || hSfx > num_sfx) {
        Com_Error(ERR_DROP, "S_SfxForHandle: %d out of range", hSfx);
    }

    return &known_sfx[hSfx - 1];
}

static sfx_t *S_AllocSfx(void)
{
    sfx_t   *sfx;
    int     i;

    // find a free sfx
    for (i = 0, sfx = known_sfx; i < num_sfx; i++, sfx++) {
        if (!sfx->name[0])
            break;
    }

    if (i == num_sfx) {
        if (num_sfx == MAX_SFX)
            return NULL;
        num_sfx++;
    }

    return sfx;
}

/*
==================
S_FindName

==================
*/
static sfx_t *S_FindName(const char *name, size_t namelen)
{
    int     i;
    sfx_t   *sfx;

    // see if already loaded
    for (i = 0, sfx = known_sfx; i < num_sfx; i++, sfx++) {
        if (!FS_pathcmp(sfx->name, name)) {
            sfx->registration_sequence = s_registration_sequence;
            return sfx;
        }
    }

    // allocate new one
    sfx = S_AllocSfx();
    if (sfx) {
        memcpy(sfx->name, name, namelen + 1);
        sfx->registration_sequence = s_registration_sequence;
    }
    return sfx;
}

/*
=====================
S_BeginRegistration

=====================
*/
void S_BeginRegistration(void)
{
    s_registration_sequence++;
    s_registering = true;
}

/*
==================
S_RegisterSound

==================
*/
qhandle_t S_RegisterSound(const char *name)
{
    char    buffer[MAX_QPATH];
    sfx_t   *sfx;
    size_t  len;

    if (!s_started)
        return 0;

    // empty names are legal, silently ignore them
    if (!*name)
        return 0;

    if (*name == '*') {
        len = Q_strlcpy(buffer, name, MAX_QPATH);
    } else if (*name == '#') {
        len = FS_NormalizePathBuffer(buffer, name + 1, MAX_QPATH);
    } else {
        len = Q_concat(buffer, MAX_QPATH, "sound/", name);
        if (len < MAX_QPATH)
            len = FS_NormalizePath(buffer);
    }

    // this MAY happen after prepending "sound/"
    if (len >= MAX_QPATH) {
        Com_DPrintf("%s: oversize name\n", __func__);
        return 0;
    }

    // normalized to empty name?
    if (len == 0) {
        Com_DPrintf("%s: empty name\n", __func__);
        return 0;
    }

    sfx = S_FindName(buffer, len);
    if (!sfx) {
        Com_DPrintf("%s: out of slots\n", __func__);
        return 0;
    }

    if (!s_registering) {
        S_LoadSound(sfx);
    }

    return (sfx - known_sfx) + 1;
}

/*
====================
S_SexedModel

The model whose voice entity entnum's "*" sound is in. An entity drawn as a
player wears the clientinfo its skinnum names (entities.c), and that is whose
voice it has: in a Quake III demo (game g_q3demo.c) only the recorded player
is entity 1, the rest are past the clients' slots, so entnum - 1 gave them
an empty slot and Quake II's male voice (Matt, 2026-12-13: "in demos the q3a
characters are making the Quake2 player sounds"). Anyone else by their
number, as before.
====================
*/
static const char *S_SexedModel(int entnum)
{
    if (entnum > 0 && entnum < MAX_EDICTS && !cl.q1vm[0]) {
        const entity_state_t *s = &cl_entities[entnum].current;

        if (s->modelindex == MODELINDEX_PLAYER && (s->skinnum & 0xff) < MAX_CLIENTS
            && cl.clientinfo[s->skinnum & 0xff].model_name[0])
            return cl.clientinfo[s->skinnum & 0xff].model_name;
    }
    if (entnum > 0 && entnum <= MAX_CLIENTS)
        return cl.clientinfo[entnum - 1].model_name;
    return cl.baseclientinfo.model_name;
}

/*
====================
S_RegisterSexedSound
====================
*/
static sfx_t *S_RegisterSexedSound(const char *model, const char *base)
{
    sfx_t           *sfx;
    char            buffer[MAX_QPATH];

    // if we can't figure it out, they're male
    if (!*model)
        model = "male";

    // a Quake III model's own voice, under Quake III's names (q3player.c)
    if (CL_Q3PlayersEnabled() && Q3P_SexedSound(model, base, buffer, sizeof(buffer)))
        return S_FindName(buffer, FS_NormalizePath(buffer));

    // Quake's Ranger: Quake's player sounds (q1player.c)
    if (Q1P_SexedSound(model, base, buffer, sizeof(buffer)))
        return S_FindName(buffer, FS_NormalizePath(buffer));

    // see if we already know of the model specific sound
    if (Q_concat(buffer, MAX_QPATH, "players/", model, "/", base + 1) >= MAX_QPATH
        && Q_concat(buffer, MAX_QPATH, "players/", "male", "/", base + 1) >= MAX_QPATH)
        return NULL;

    sfx = S_FindName(buffer, FS_NormalizePath(buffer));

    // see if it exists
    if (sfx && !sfx->truename && !s_registering && !S_LoadSound(sfx)) {
        // no, revert to the male sound in the pak0.pak
        if (Q_concat(buffer, MAX_QPATH, "sound/player/male/", base + 1) < MAX_QPATH) {
            FS_NormalizePath(buffer);
            sfx->error = Q_ERR_SUCCESS;
            sfx->truename = S_CopyString(buffer);
        }
    }

    return sfx;
}

static void S_RegisterSexedSounds(void)
{
    int     sounds[MAX_SFX];
    int     i, j, total;
    sfx_t   *sfx;

    // find sexed sounds
    total = 0;
    for (i = 0, sfx = known_sfx; i < num_sfx; i++, sfx++) {
        if (sfx->name[0] != '*')
            continue;
        if (sfx->registration_sequence != s_registration_sequence)
            continue;
        sounds[total++] = i;
    }

    // register sounds for baseclientinfo and other valid clientinfos
    for (i = 0; i <= MAX_CLIENTS; i++) {
        if (i > 0 && !cl.clientinfo[i - 1].model_name[0])
            continue;
        for (j = 0; j < total; j++) {
            sfx = &known_sfx[sounds[j]];
            S_RegisterSexedSound(i ? cl.clientinfo[i - 1].model_name : cl.baseclientinfo.model_name, sfx->name);
        }
    }
}

/*
=====================
S_EndRegistration

=====================
*/
void S_EndRegistration(void)
{
    int     i;
    sfx_t   *sfx;
#if USE_SNDDMA
    sfxcache_t *sc;
    int     size;
#endif

    S_RegisterSexedSounds();

    // clear playsound list, so we don't free sfx still present there
    S_StopAllSounds();

    // free any sounds not from this registration sequence
    for (i = 0, sfx = known_sfx; i < num_sfx; i++, sfx++) {
        if (!sfx->name[0])
            continue;
        if (sfx->registration_sequence != s_registration_sequence) {
            // don't need this sound
            S_FreeSound(sfx);
            continue;
        }
#if USE_OPENAL
        if (s_started == SS_OAL)
            continue;
#endif
#if USE_SNDDMA
        // make sure it is paged in
        sc = sfx->cache;
        if (sc) {
            size = sc->length * sc->width;
            Com_PageInMemory(sc, size);
        }
#endif
    }

    // load everything in
    for (i = 0, sfx = known_sfx; i < num_sfx; i++, sfx++) {
        if (!sfx->name[0])
            continue;
        S_LoadSound(sfx);
    }

    s_registering = false;
}


//=============================================================================

/*
=================
S_PickChannel

picks a channel based on priorities, empty slots, number of channels
=================
*/
channel_t *S_PickChannel(int entnum, int entchannel)
{
    int         ch_idx;
    int         first_to_die;
    int         life_left;
    channel_t   *ch;
    bool        replace = false;
    int         quiet_loop = -1;    // s_loops_yield: the quietest loop's voice
    float       quiet_gain = 0;

    if (entchannel < 0)
        Com_Error(ERR_DROP, "S_PickChannel: entchannel < 0");

// Check for replacement sound, or find the best one to replace
    first_to_die = -1;
    life_left = 0x7fffffff;
    for (ch_idx = 0; ch_idx < s_numchannels; ch_idx++) {
        ch = &channels[ch_idx];
        // channel 0 never overrides unless out of channels
        if (ch->entnum == entnum && ch->entchannel == entchannel && entchannel != 0) {
            if (entchannel > 255 && ch->sfx) {
                s_vs_drops++;
                return NULL; // channels >255 never override
            }
            // always override sound from same entity
            first_to_die = ch_idx;
            replace = true;
            break;
        }

        // don't let monster sounds override player sounds
        if (ch->entnum == listener_entnum && entnum != listener_entnum && ch->sfx)
            continue;

#if USE_OPENAL
        if (s_started == SS_OAL && ch->sfx && ch->autosound && s_loops_yield->integer) {
            const float gain = AL_LoopVoiceGain(ch);
            if (quiet_loop < 0 || gain < quiet_gain) {
                quiet_loop = ch_idx;
                quiet_gain = gain;
            }
        }
#endif

        if (ch->end - paintedtime < life_left) {
            life_left = ch->end - paintedtime;
            first_to_die = ch_idx;
        }
    }

    // no voice free and none of this entity's own to replace: the quietest
    // loop's, rather than a sound still playing (s_loops_yield)
    if (!replace && quiet_loop >= 0 && first_to_die >= 0 && channels[first_to_die].sfx &&
        life_left > S_YIELD_LEFT_MSEC)
        first_to_die = quiet_loop;

    if (first_to_die == -1) {
        s_vs_drops++;
        return NULL;
    }

    ch = &channels[first_to_die];

    // s_voice_stats: a sound losing its voice while still playing, to a sound
    // that is not its own entity's replacement on the same channel.
    if (ch->sfx && !replace) {
        const int left = ch->end - paintedtime;

        s_vs_steals++;
        if (ch->autosound)
            s_vs_loops++;
        else if (left > 250)
            s_vs_cut++;

        s_vs_stolen.set = true;
        s_vs_stolen.loop = ch->autosound;
        s_vs_stolen.entnum = ch->entnum;
        s_vs_stolen.left = left;
        Q_strlcpy(s_vs_stolen.name, ch->sfx->name, sizeof(s_vs_stolen.name));
    }
#if USE_OPENAL
    if (s_started == SS_OAL && ch->sfx)
        AL_StopChannel(ch);
#endif
    memset(ch, 0, sizeof(*ch));

    return ch;
}

#if USE_SNDDMA

/*
=================
S_SpatializeOrigin

Used for spatializing channels and autosounds
=================
*/
void S_SpatializeOrigin(const vec3_t origin, float master_vol, float dist_mult, int *left_vol, int *right_vol)
{
    vec_t       dot;
    vec_t       gain;
    vec_t       lscale, rscale, scale;
    vec3_t      source_vec;

    if (cls.state != ca_active) {
        *left_vol = *right_vol = 255;
        return;
    }

// calculate stereo seperation and distance attenuation
    VectorSubtract(origin, listener_origin, source_vec);

    gain = S_Falloff(VectorNormalize(source_vec), dist_mult);

    dot = DotProduct(listener_right, source_vec);
    if (s_swapstereo->integer)
        dot = -dot;

    if (dma.channels == 1 || !dist_mult) {
        // no attenuation = no spatialization
        rscale = 1.0f;
        lscale = 1.0f;
    } else {
        rscale = 0.5f * (1.0f + dot);
        lscale = 0.5f * (1.0f - dot);
    }

    master_vol *= 255.0f;

    // add in distance effect
    scale = gain * rscale;
    *right_vol = (int)(master_vol * scale);
    if (*right_vol < 0)
        *right_vol = 0;

    scale = gain * lscale;
    *left_vol = (int)(master_vol * scale);
    if (*left_vol < 0)
        *left_vol = 0;
}

/*
=================
S_Spatialize
=================
*/
static void S_Spatialize(channel_t *ch)
{
    vec3_t      origin;

    // anything coming from the view entity will always be full volume
    if (ch->entnum == -1 || ch->entnum == listener_entnum) {
        ch->leftvol = ch->master_vol * 255;
        ch->rightvol = ch->master_vol * 255;
        return;
    }

    if (ch->fixed_origin) {
        VectorCopy(ch->origin, origin);
    } else {
        CL_GetEntitySoundOrigin(ch->entnum, origin);
    }

    S_SpatializeOrigin(origin, ch->master_vol, ch->dist_mult, &ch->leftvol, &ch->rightvol);
}

#endif

/*
=================
S_DistMult

An ATTN_ value as the falloff slope the mixers actually use. THE ONE COPY of this
mapping - both S_IssuePlaysound and S_AttenuationRange go through it, because a
caller that wants to know how far its own sound carries has to agree with the
mixer exactly or it culls in the wrong place.

Note the `== ATTN_STATIC` rather than `>=`: the 0.001 scale applies at that single
value, so the slope DOUBLES discontinuously at 3 and then folds back - attenuation
4 attenuates LESS than 3. That is the original behaviour and callers pass the
named constants, so it is preserved rather than smoothed. It is also why values
above ATTN_STATIC are not worth offering to anyone.
=================
*/
float S_DistMult(float attenuation)
{
    if (attenuation == ATTN_STATIC)
        return attenuation * 0.001f;

    return attenuation * 0.0005f;
}

/*
=================
S_Falloff

How much of a sound this far away is heard, by its channel's dist_mult:

  0     no falloff: ATTN_NONE, full volume the entire level
  > 0   Quake II's, LINEAR - full out to SOUND_FULLVOLUME, then down in a
        straight line to EXACTLY silent at SOUND_FULLVOLUME + 1 / dist_mult
  < 0   real sound's, 1/r - full out to -dist_mult units (S_FalloffRef), then
        6 dB quieter each time the distance doubles, and never silent

Every mixer goes through this one copy: S_SpatializeOrigin, the Steam Audio
mixer, and OpenAL as the matching AL_LINEAR_DISTANCE_CLAMPED or
AL_INVERSE_DISTANCE_CLAMPED per source (al.c).
=================
*/
float S_Falloff(float dist, float dist_mult)
{
    float gain;

    if (dist_mult < 0)
        return dist > -dist_mult ? -dist_mult / dist : 1.0f;

    gain = 1.0f - max(dist - SOUND_FULLVOLUME, 0) * dist_mult;
    return min(max(gain, 0.0f), 1.0f);
}

/*
=================
S_FalloffRef

The reference distance of real sound's falloff (S_Falloff), for a Quake II
slope. A sound is at full volume out to there, then 6 dB quieter each time
the distance doubles; real sound falls off the same way whatever made it.

What the distance really sets is how loud a thing is, which Quake II's sounds
do not say: a source twice as loud is at full volume twice as far out, and 6
dB louder everywhere past it. Its attenuations are its stand-in, and say it
only roughly - straight lines that for ATTN_NORM, gunfire and monsters
waking, fell just 6 dB in 1000 units. Matched to them, 1/r stayed full out to
540 units, and a monster calling from across a canyon sounded right beside
you. So ATTN_NORM's is s_falloff_dist, 160 units (5 m): -6 dB at 320, -12 at
640, -18 at 1280. Quake II's own full-volume radius, SOUND_FULLVOLUME's 80,
put one across a room too far off.

The ambient sounds, ATTN_STATIC and every loop sound - hums, flies, fans -
are s_falloff_ambient of that, and ATTN_IDLE's in between in the proportion
of the distances Quake II's lines carried them. Given gunfire's level, a
map's dozens of hums drowned the fighting.
=================
*/
static float S_HalfVolume(float dist_mult)
{
    return SOUND_FULLVOLUME + 0.5f / dist_mult;
}

static float S_FalloffRef(float dist_mult)
{
    float norm = S_HalfVolume(S_DistMult(ATTN_NORM));
    float quiet = logf(Cvar_ClampValue(s_falloff_ambient, 0.05f, 1)) /
                  logf(S_HalfVolume(SOUND_LOOPATTENUATE) / norm);

    return Cvar_ClampValue(s_falloff_dist, 1, 8192) * powf(S_HalfVolume(dist_mult) / norm, quiet);
}

// s_falloff 1 is in force: in single player only, as in multiplayer how far a
// sound carries is part of the game
static bool S_RealFalloff(void)
{
    if (!s_falloff || s_falloff->integer <= 0 || cl.maxclients > 1)
        return false;

#if USE_OPENAL
    // OpenAL takes it per source, not on its own mixer (al.c)
    if (s_started == SS_OAL && !al_source_distance_model)
        return false;
#endif

    return true;
}

// a channel's dist_mult (S_Falloff) for a Quake II slope, as s_falloff says
static float S_FalloffMult(float dist_mult)
{
    if (!dist_mult || !S_RealFalloff())
        return dist_mult;

    return -S_FalloffRef(dist_mult);
}

// a channel's dist_mult for a sound started at this attenuation
float S_ChannelDistMult(float attenuation)
{
    return S_FalloffMult(S_DistMult(attenuation));
}

// a channel's dist_mult for an entity's loop sound
float S_LoopDistMult(void)
{
    return S_FalloffMult(SOUND_LOOPATTENUATE);
}

/*
=================
S_BoundedDistMult

A channel's dist_mult for a sound that keeps Quake II's straight line whatever
s_falloff says, to silence at `range` times the distance this attenuation's
would reach it at: one that goes on so long that heard all over the level it
would wear thin - a flare burns for a minute (CL_ParseTEnt).
=================
*/
static float S_BoundedDistMult(float attenuation, float range)
{
    float dist_mult = S_DistMult(attenuation);

    if (!dist_mult)
        return 0;

    range *= SOUND_FULLVOLUME + 1 / dist_mult;
    return 1 / max(range - SOUND_FULLVOLUME, 1.0f);
}

/*
=================
S_AttenuationRange

How far a sound started at this attenuation carries, in units, or 0 if it carries
forever.

Quake II's falloff is LINEAR, not inverse-square: gain is
1 - dist_mult * (dist - SOUND_FULLVOLUME) (S_Falloff). So there is a finite
distance at which a sound goes EXACTLY silent rather than merely quiet, and this
returns it - ATTN_NORM 2080 units, ATTN_IDLE 1080, ATTN_STATIC 413. Real sound's
(s_falloff 1) never goes silent, so under it this is 0.

Worth having for a caller that rate limits or thins its own sounds: past this
range a sound cannot be heard at all, so letting one through spends a voice and a
slot in that caller's budget on nothing. See CL_BloodSoundRange.
=================
*/
float S_AttenuationRange(float attenuation)
{
    if (attenuation <= 0.f)
        return 0.f;             // ATTN_NONE - full volume the entire level

    if (S_RealFalloff())
        return 0.f;             // 1/r: quieter and quieter, never silent

    return SOUND_FULLVOLUME + 1.f / S_DistMult(attenuation);
}

/*
=================
S_AllocPlaysound
=================
*/
static playsound_t *S_AllocPlaysound(void)
{
    playsound_t *ps;

    ps = s_freeplays.next;
    if (ps == &s_freeplays)
        return NULL;        // no free playsounds

    // unlink from freelist
    ps->prev->next = ps->next;
    ps->next->prev = ps->prev;

    return ps;
}


/*
=================
S_FreePlaysound
=================
*/
static void S_FreePlaysound(playsound_t *ps)
{
    // unlink from channel
    ps->prev->next = ps->next;
    ps->next->prev = ps->prev;

    // add to free list
    ps->next = s_freeplays.next;
    s_freeplays.next->prev = ps;
    ps->prev = &s_freeplays;
    s_freeplays.next = ps;
}

/*
===============
S_IssuePlaysound

Take the next playsound and begin it on the channel
This is never called directly by S_Play*, but only
by the update loop.
===============
*/
void S_IssuePlaysound(playsound_t *ps)
{
    channel_t   *ch;
    sfxcache_t  *sc;

#if USE_DEBUG
    if (s_show->integer)
        Com_Printf("Issue %i\n", ps->begin);
#endif
    // pick a channel to play on
    s_vs_stolen.set = false;
    ch = S_PickChannel(ps->entnum, ps->entchannel);
    if (!ch) {
        if (s_voice_stats->integer > 1)
            Com_Printf("voice: none for %s (ent %d)\n", ps->sfx->name, ps->entnum);
        S_FreePlaysound(ps);
        return;
    }
    if (s_vs_stolen.set && s_voice_stats->integer > 1)
        Com_Printf("voice: %s (ent %d) cut %s%d ms early for %s (ent %d)\n",
                   s_vs_stolen.name, s_vs_stolen.entnum, s_vs_stolen.loop ? "(loop) " : "",
                   s_vs_stolen.left, ps->sfx->name, ps->entnum);

    sc = S_LoadSound(ps->sfx);
    if (!sc) {
        Com_Printf("S_IssuePlaysound: couldn't load %s\n", ps->sfx->name);
        S_FreePlaysound(ps);
        return;
    }

    // spatialize
    if (ps->bound > 0)
        ch->dist_mult = S_BoundedDistMult(ps->attenuation, ps->bound);
    else
        ch->dist_mult = S_ChannelDistMult(ps->attenuation);
    ch->master_vol = ps->volume;
    ch->entnum = ps->entnum;
    ch->entchannel = ps->entchannel;
    ch->sfx = ps->sfx;
    VectorCopy(ps->origin, ch->origin);
    ch->fixed_origin = ps->fixed_origin;

#if USE_OPENAL
    if (s_started == SS_OAL)
        AL_PlayChannel(ch);
#endif

#if USE_SNDDMA
    if (s_started == SS_DMA)
        S_Spatialize(ch);
#endif

    ch->pos = 0;
    ch->end = paintedtime + sc->length;

    // free the playsound
    S_FreePlaysound(ps);
}

// =======================================================================
// Start a sound effect
// =======================================================================

/*
====================
S_QueueSound

Validates the parms and ques the sound up
if pos is NULL, the sound will be dynamically sourced from the entity
Entchannel 0 will never override a playing sound
`bound`: see S_StartBoundedSound, 0 for none
====================
*/
static void S_QueueSound(const vec3_t origin, int entnum, int entchannel, qhandle_t hSfx, float vol, float attenuation, float timeofs, float bound)
{
    sfxcache_t  *sc;
    playsound_t *ps, *sort;
    sfx_t       *sfx;

    if (!s_started)
        return;
    if (!s_active)
        return;

    if (!(sfx = S_SfxForHandle(hSfx))) {
        return;
    }

     if (sfx->name[0] == '*') {
        sfx = S_RegisterSexedSound(S_SexedModel(entnum), sfx->name);
        if (!sfx)
            return;
    }

    // make sure the sound is loaded
    sc = S_LoadSound(sfx);
    if (!sc)
        return;     // couldn't load the sound's data

    // make the playsound_t
    ps = S_AllocPlaysound();
    if (!ps)
        return;

    if (origin) {
        VectorCopy(origin, ps->origin);
        ps->fixed_origin = true;
    } else {
        ps->fixed_origin = false;
    }

    ps->entnum = entnum;
    ps->entchannel = entchannel;
    ps->attenuation = attenuation;
    ps->bound = bound;
    ps->volume = vol;
    ps->sfx = sfx;

#if USE_OPENAL
    if (s_started == SS_OAL)
        ps->begin = paintedtime + timeofs * 1000;
#endif

#if USE_SNDDMA
    if (s_started == SS_DMA)
        ps->begin = DMA_DriftBeginofs(timeofs);
#endif

    // sort into the pending sound list
    for (sort = s_pendingplays.next; sort != &s_pendingplays && sort->begin < ps->begin; sort = sort->next)
        ;

    ps->next = sort;
    ps->prev = sort->prev;

    ps->next->prev = ps;
    ps->prev->next = ps;
}

void S_StartSound(const vec3_t origin, int entnum, int entchannel, qhandle_t hSfx, float vol, float attenuation, float timeofs)
{
    S_QueueSound(origin, entnum, entchannel, hSfx, vol, attenuation, timeofs, 0);
}

// One that falls off as Quake II's did whatever s_falloff says, to silence at
// `range` times the distance its attenuation would: S_BoundedDistMult.
void S_StartBoundedSound(const vec3_t origin, int entnum, int entchannel, qhandle_t hSfx, float vol, float attenuation, float timeofs, float range)
{
    S_QueueSound(origin, entnum, entchannel, hSfx, vol, attenuation, timeofs, max(range, 0.1f));
}

void S_ParseStartSound(void)
{
    qhandle_t handle = cl.sound_precache[snd.index];

    if (!handle)
        return;

#if USE_DEBUG
    if (developer->integer && !(snd.flags & SND_POS))
        CL_CheckEntityPresent(snd.entity, "sound");
#endif

    S_StartSound((snd.flags & SND_POS) ? snd.pos : NULL,
                 snd.entity, snd.channel, handle,
                 snd.volume, snd.attenuation, snd.timeofs);
}

/*
==================
S_StartLocalSound
==================
*/
void S_StartLocalSound(const char *sound)
{
    if (s_started) {
        qhandle_t sfx = S_RegisterSound(sound);
        S_StartSound(NULL, listener_entnum, 0, sfx, 1, ATTN_NONE, 0);
    }
}

void S_StartLocalSound_(const char *sound)
{
    if (s_started) {
        qhandle_t sfx = S_RegisterSound(sound);
        S_StartSound(NULL, listener_entnum, 256, sfx, 1, ATTN_NONE, 0);
    }
}

/*
==================
S_StopAllSounds
==================
*/
void S_StopAllSounds(void)
{
    int     i;

    if (!s_started)
        return;

    // clear all the playsounds
    memset(s_playsounds, 0, sizeof(s_playsounds));
    s_freeplays.next = s_freeplays.prev = &s_freeplays;
    s_pendingplays.next = s_pendingplays.prev = &s_pendingplays;

    for (i = 0; i < MAX_PLAYSOUNDS; i++) {
        s_playsounds[i].prev = &s_freeplays;
        s_playsounds[i].next = s_freeplays.next;
        s_playsounds[i].prev->next = &s_playsounds[i];
        s_playsounds[i].next->prev = &s_playsounds[i];
    }

#if USE_OPENAL
    if (s_started == SS_OAL)
        AL_StopAllChannels();
#endif

#if USE_SNDDMA
    if (s_started == SS_DMA)
        DMA_ClearBuffer();
#endif

    // clear all the channels
    memset(channels, 0, sizeof(channels));
}

// =======================================================================
// Update sound buffer
// =======================================================================

void S_BuildSoundList(int *sounds)
{
    int         i;
    int         num;
    entity_state_t  *ent;

    for (i = 0; i < cl.frame.numEntities; i++) {
        num = (cl.frame.firstEntity + i) & PARSE_ENTITIES_MASK;
        ent = &cl.entityStates[num];
        if (s_ambient->integer == 2 && !ent->modelindex) {
            sounds[i] = 0;
        } else if (s_ambient->integer == 3 && ent->number != listener_entnum) {
            sounds[i] = 0;
        } else {
            sounds[i] = ent->sound;
        }
    }
}

#if USE_SNDDMA

/*
==================
S_AddLoopSounds

Entities with a ->sound field will generated looped sounds
that are automatically started, stopped, and merged together
as the entities are sent to the client
==================
*/
static void S_AddLoopSounds(void)
{
    int         i, j;
    int         sounds[MAX_EDICTS];
    int         left, right, left_total, right_total;
    channel_t   *ch;
    sfx_t       *sfx;
    sfxcache_t  *sc;
    int         num;
    entity_state_t  *ent;
    vec3_t      origin;

    if (cls.state != ca_active || !s_active || sv_paused->integer || !s_ambient->integer) {
        return;
    }

    S_BuildSoundList(sounds);

    for (i = 0; i < cl.frame.numEntities; i++) {
        if (!sounds[i])
            continue;

        sfx = S_SfxForHandle(cl.sound_precache[sounds[i]]);
        if (!sfx)
            continue;       // bad sound effect
        sc = sfx->cache;
        if (!sc)
            continue;

        num = (cl.frame.firstEntity + i) & PARSE_ENTITIES_MASK;
        ent = &cl.entityStates[num];

        // find the total contribution of all sounds of this type
        CL_GetEntitySoundOrigin(ent->number, origin);
        S_SpatializeOrigin(origin, 1.0f, S_LoopDistMult(),
                           &left_total, &right_total);
        for (j = i + 1; j < cl.frame.numEntities; j++) {
            if (sounds[j] != sounds[i])
                continue;
            sounds[j] = 0;  // don't check this again later

            num = (cl.frame.firstEntity + j) & PARSE_ENTITIES_MASK;
            ent = &cl.entityStates[num];

            CL_GetEntitySoundOrigin(ent->number, origin);
            S_SpatializeOrigin(origin, 1.0f, S_LoopDistMult(),
                               &left, &right);
            left_total += left;
            right_total += right;
        }

        if (left_total == 0 && right_total == 0)
            continue;       // not audible

        // allocate a channel
        ch = S_PickChannel(0, 0);
        if (!ch)
            return;

        if (left_total > 255)
            left_total = 255;
        if (right_total > 255)
            right_total = 255;
        ch->leftvol = left_total;
        ch->rightvol = right_total;
        ch->autosound = true;   // remove next frame
        ch->sfx = sfx;
        ch->pos = paintedtime % sc->length;
        ch->end = paintedtime + sc->length - ch->pos;
    }
}

#endif

/*
============
S_Update

Called once each time through the main loop
============
*/
// Voices playing nothing. Purely cosmetic sounds (blood) start only into one, so
// they never cut off a sound that is playing - see s_voice_stats.
int S_FreeChannels(void)
{
    int n = 0;

    if (!s_started)
        return 0;

    for (int i = 0; i < s_numchannels; i++)
        n += !channels[i].sfx;
    return n;
}

// s_voice_stats 1: once a second - see its declaration.
static void S_VoiceStatsFrame(void)
{
    if (!s_voice_stats->integer) {
        s_vs_steals = s_vs_loops = s_vs_cut = s_vs_drops = 0;
        s_vs_min_free = MAX_CHANNELS;
        s_vs_max_loops = 0;
        return;
    }

    int loops = 0, used = 0;
    for (int i = 0; i < s_numchannels; i++) {
        if (!channels[i].sfx)
            continue;
        used++;
        loops += channels[i].autosound;
    }
    s_vs_min_free = min(s_vs_min_free, s_numchannels - used);
    s_vs_max_loops = max(s_vs_max_loops, loops);

    if (cls.realtime >= s_vs_time && cls.realtime - s_vs_time < 1000)
        return;
    s_vs_time = cls.realtime;

    Com_Printf("voices %d: fewest free %d, most loops %d | %d cut off while playing "
               "(%d loops, %d with over 250 ms to go), %d got no voice\n",
               s_numchannels, s_vs_min_free, s_vs_max_loops,
               s_vs_steals, s_vs_loops, s_vs_cut, s_vs_drops);

    s_vs_steals = s_vs_loops = s_vs_cut = s_vs_drops = 0;
    s_vs_min_free = MAX_CHANNELS;
    s_vs_max_loops = 0;
}

void S_Update(void)
{
#if USE_SNDDMA
    int         i;
    channel_t   *ch;
#endif

    if (cvar_modified & CVAR_SOUND) {
        Cbuf_AddText(&cmd_buffer, "snd_restart\n");
        cvar_modified &= ~CVAR_SOUND;
        return;
    }

    if (!s_started)
        return;

    // if the laoding plaque is up, clear everything
    // out to make sure we aren't looping a dirty
    // dma buffer while loading
    if (cls.state == ca_loading) {
        // S_ClearBuffer should be already done in S_StopAllSounds
        return;
    }

    // set listener entity number
    // other parameters should be already set up by CL_CalcViewValues
    if (cl.clientNum == -1 || cl.frame.clientNum == CLIENTNUM_NONE) {
        listener_entnum = -1;
    } else {
        listener_entnum = cl.frame.clientNum + 1;
    }

#if USE_OPENAL
    if (s_started == SS_OAL) {
		OGG_Stream();
		AL_Update();
        S_VoiceStatsFrame();
        return;
    }
#endif

#if USE_SNDDMA
    // rebuild scale tables if volume is modified
    if (s_volume->modified)
        S_InitScaletable();

    // update spatialization for dynamic sounds
    ch = channels;
    for (i = 0; i < s_numchannels; i++, ch++) {
        if (!ch->sfx)
            continue;
        if (ch->autosound) {
            // autosounds are regenerated fresh each frame
            memset(ch, 0, sizeof(*ch));
            continue;
        }
        S_Spatialize(ch);         // respatialize channel
        if (!ch->leftvol && !ch->rightvol) {
            memset(ch, 0, sizeof(*ch));
            continue;
        }
    }

    // add loopsounds
    S_AddLoopSounds();

    OGG_Stream();

#ifdef USE_DEBUG
    //
    // debugging output
    //
    if (s_show->integer) {
        int total = 0;
        ch = channels;
        for (i = 0; i < s_numchannels; i++, ch++)
            if (ch->sfx && (ch->leftvol || ch->rightvol)) {
                Com_Printf("%3i %3i %s\n", ch->leftvol, ch->rightvol, ch->sfx->name);
                total++;
            }

        if (s_show->integer > 1 || total) {
            Com_Printf("----(%i)---- painted: %i\n", total, paintedtime);
        }
    }
#endif

// mix some sound
    DMA_Update();
#endif
}

float S_GetLinearVolume(float perceptual)
{
    float volume = perceptual;
    
    // clamp anything below 1% to zero
    if (volume < 0.01f)
        return 0.f;

    // 50 dB exponential curve
    // more info: https://www.dr-lex.be/info-stuff/volumecontrols.html 
    volume = 0.003161f * expf(perceptual * 5.757f);

    // upper limit
    volume = min(1.f, volume);

    return volume;
}

