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

#include "g_local.h"

game_locals_t   game;
level_locals_t  level;
game_import_t   gi;
game_export_t   globals;
spawn_temp_t    st;

int sm_meat_index;
int snd_fry;
int meansOfDeath;

edict_t     *g_edicts;

cvar_t  *deathmatch;
cvar_t  *coop;
cvar_t  *dmflags;
cvar_t  *skill;
cvar_t  *fraglimit;
cvar_t  *timelimit;
cvar_t  *password;
cvar_t  *spectator_password;
cvar_t  *needpass;
cvar_t  *maxclients;
cvar_t  *maxspectators;
cvar_t  *maxentities;
cvar_t  *g_select_empty;
cvar_t  *g_debug_monster_paths;
cvar_t  *dedicated;
cvar_t  *cl_md5_models;
cvar_t  *nomonsters;
cvar_t  *aimfix;

cvar_t  *filterban;

cvar_t  *sv_maxvelocity;
cvar_t  *sv_gravity;

cvar_t  *sv_rollspeed;
cvar_t  *g_tracker_drag;
cvar_t  *g_tracker_lift;
cvar_t  *sv_rollangle;
cvar_t  *gun_x;
cvar_t  *gun_y;
cvar_t  *gun_z;

cvar_t  *run_pitch;
cvar_t  *run_roll;
cvar_t  *bob_up;
cvar_t  *bob_pitch;
cvar_t  *bob_roll;

cvar_t  *sv_cheats;

cvar_t  *flood_msgs;
cvar_t  *flood_persecond;
cvar_t  *flood_waitdelay;

cvar_t  *sv_maplist;

cvar_t  *sv_features;

cvar_t  *sv_flaregun;
cvar_t  *g_ludicrous_gibs;
cvar_t  *g_duck_hitbox;
cvar_t  *g_no_janitor;
cvar_t  *g_quick_weapon_switch;
cvar_t  *g_instant_weapon_switch;

char* GetFuncTrainTargetList(const char* entities);
char* GetValueFromList(const char** list);
void CreateListOfPaths(const char* entities, const char* outString);
void SpawnEntities(const char *mapname, const char *entities, const char *spawnpoint, qboolean isMguMap);

void ClientThink(edict_t *ent, usercmd_t *cmd);
qboolean ClientConnect(edict_t *ent, char *userinfo);
void ClientUserinfoChanged(edict_t *ent, char *userinfo);
void ClientDisconnect(edict_t *ent);
void ClientBegin(edict_t *ent);
void ClientCommand(edict_t *ent);
void RunEntity(edict_t *ent);
void WriteGame(const char *filename, qboolean autosave);
void ReadGame(const char *filename);
void WriteLevel(const char *filename);
void ReadLevel(const char *filename);
void InitGame(void);
void G_RunFrame(void);
int GetPlayerWaterLevel(void);


//===================================================================


void ShutdownGame(void)
{
    gi.dprintf("==== ShutdownGame ====\n");

    // forget the navmesh before its TAG_LEVEL memory goes away, so a restart
    // does not find Nav_Loaded() true with dangling pointers behind it
    Nav_Free();

    // Quake III's bot library keeps its memory on the C heap (g_q3bot.c)
    BotEngine_Shutdown();

    // Quake 1's progs were TAG_LEVEL too
    QC_FreeProgs();

    gi.FreeTags(TAG_LEVEL);
    gi.FreeTags(TAG_GAME);
}

/*
============
InitGame

This will be called when the dll is first loaded, which
only happens when a new game is started or a save game
is loaded.
============
*/
void InitGame(void)
{
    gi.dprintf("==== InitGame ====\n");

    Q_srand(time(NULL));

    gun_x = gi.cvar("gun_x", "0", 0);
    gun_y = gi.cvar("gun_y", "0", 0);
    gun_z = gi.cvar("gun_z", "0", 0);

    //FIXME: sv_ prefix is wrong for these
    sv_rollspeed = gi.cvar("sv_rollspeed", "200", 0);
    // ROGUE disruptor drag - see tracker_pain_daemon_think in g_weapon.c
    // units per SECOND of sustained backwards drag while the shell lasts,
    // and how much of that is upward. 0 drag restores rogue's single impulse.
    g_tracker_drag = gi.cvar("g_tracker_drag", "220", 0);
    g_tracker_lift = gi.cvar("g_tracker_lift", "70", 0);
    sv_rollangle = gi.cvar("sv_rollangle", "2", 0);
    sv_maxvelocity = gi.cvar("sv_maxvelocity", "2000", 0);
    sv_gravity = gi.cvar("sv_gravity", "800", 0);

    // noset vars
    dedicated = gi.cvar("dedicated", "0", CVAR_NOSET);

    // Registered by the refresh in src/refresh/models.c, which shares this
    // process in single player, so this picks up the live client value rather
    // than creating a new cvar.  See M_RereleaseAnims().
    cl_md5_models = gi.cvar("cl_md5_models", "1", 0);

    nomonsters = gi.cvar("nomonsters", "0", 0);
	
    aimfix = gi.cvar("aimfix", "0", CVAR_ARCHIVE);

    // latched vars
    sv_cheats = gi.cvar("cheats", "0", CVAR_SERVERINFO | CVAR_LATCH);
    gi.cvar("gamename", GAMEVERSION , CVAR_SERVERINFO | CVAR_LATCH);
    gi.cvar("gamedate", __DATE__ , CVAR_SERVERINFO | CVAR_LATCH);

    maxclients = gi.cvar("maxclients", "4", CVAR_SERVERINFO | CVAR_LATCH);
    maxspectators = gi.cvar("maxspectators", "4", CVAR_SERVERINFO);
    deathmatch = gi.cvar("deathmatch", "0", CVAR_LATCH);
    coop = gi.cvar("coop", "0", CVAR_LATCH);
    skill = gi.cvar("skill", "1", CVAR_LATCH);
    maxentities = gi.cvar("maxentities", "4096", CVAR_LATCH);

    // change anytime vars
    dmflags = gi.cvar("dmflags", "0", CVAR_SERVERINFO);
    fraglimit = gi.cvar("fraglimit", "0", CVAR_SERVERINFO);
    timelimit = gi.cvar("timelimit", "0", CVAR_SERVERINFO);
    password = gi.cvar("password", "", CVAR_USERINFO);
    spectator_password = gi.cvar("spectator_password", "", CVAR_USERINFO);
    needpass = gi.cvar("needpass", "0", CVAR_SERVERINFO);
    filterban = gi.cvar("filterban", "1", 0);

    g_select_empty = gi.cvar("g_select_empty", "0", CVAR_ARCHIVE);
    // [rerelease] 1 = print each navmesh-pathing monster's route once a second
    g_debug_monster_paths = gi.cvar("g_debug_monster_paths", "0", 0);

    run_pitch = gi.cvar("run_pitch", "0.002", 0);
    run_roll = gi.cvar("run_roll", "0.005", 0);
    bob_up  = gi.cvar("bob_up", "0.005", 0);
    bob_pitch = gi.cvar("bob_pitch", "0.002", 0);
    bob_roll = gi.cvar("bob_roll", "0.002", 0);

    // flood control
    flood_msgs = gi.cvar("flood_msgs", "4", 0);
    flood_persecond = gi.cvar("flood_persecond", "4", 0);
    flood_waitdelay = gi.cvar("flood_waitdelay", "10", 0);

    // dm map list
    sv_maplist = gi.cvar("sv_maplist", "", 0);

    // obtain server features
    sv_features = gi.cvar("sv_features", NULL, 0);

	// flare gun switch: 
	//   0 = no flare gun
	//   1 = spawn with the flare gun
	//   2 = spawn with the flare gun and some grenades
	sv_flaregun = gi.cvar("sv_flaregun", "2", 0);

    // "Ludicrous Gibs" - the fork's exaggerated gore: far more gib chunks, a
    // heavier blood trail, gibs that never expire, and corpses that can be
    // shot apart in stages after they are already dead. Off by default, so a
    // fresh install plays with stock Quake II behaviour. The client registers
    // the same cvar (see cl_ludicrous_gibs' twin in cl_init) so it exists in
    // the menu before any map is loaded, and so the particle side can read it.
    g_ludicrous_gibs = gi.cvar("g_ludicrous_gibs", "0", CVAR_ARCHIVE);
    // 1: a ducked monster's box follows its animation (M_UpdateDuckBox);
    // 0: id's fixed 32-unit crouch
    g_duck_hitbox = gi.cvar("g_duck_hitbox", "1", CVAR_ARCHIVE);

    // Gibs, heads and debris stay where they land - see KEEP_GIBS(). Registered
    // by the client too, so the Effects menu can offer it before a game library
    // is loaded; one name, one object, exactly as g_ludicrous_gibs does it.
    // off by default (Matt, 2026-11-25: kept gibs and corpses may cost Quake III
    // deathmatch); his own config turns it on
    g_no_janitor = gi.cvar("g_no_janitor", "0", CVAR_ARCHIVE);

    // Rerelease weapon switching. id's names and id's defaults: the rerelease
    // raises and lowers weapons at 20 Hz rather than 10, which is why switching
    // feels noticeably faster there, and it plays weapons/change.wav on the
    // swap. BOTH ARE IGNORED OUTSIDE `game rerelease` - stock baseq2 plays with
    // stock Q2RTX weapon timing no matter what these say. The client registers
    // the same names (see cl_init) so the Player Setup menu can offer them
    // before any map is loaded, exactly as g_ludicrous_gibs does.
    // Divergence from id: NOT latched. Theirs are CVAR_LATCH; a menu toggle
    // that only takes effect on the next map would just read as broken.
    g_quick_weapon_switch = gi.cvar("g_quick_weapon_switch", "1", CVAR_ARCHIVE);
    g_instant_weapon_switch = gi.cvar("g_instant_weapon_switch", "0", CVAR_ARCHIVE);

    // rerelease localized strings; safe to call more than once
    L10N_Init();

    // export our own features
    gi.cvar_forceset("g_features", va("%d", G_FEATURES));

    // items
    InitItems();

    game.helpmessage1[0] = 0;
    game.helpmessage2[0] = 0;

    // initialize all entities for this game

	game.maxentities = 4096;
    clamp(game.maxentities, (int)maxclients->value + 1, MAX_EDICTS);
    g_edicts = gi.TagMalloc(game.maxentities * sizeof(g_edicts[0]), TAG_GAME);
    globals.edicts = g_edicts;
    globals.max_edicts = game.maxentities;

    // initialize all clients for this game
    game.maxclients = maxclients->value;
    game.clients = gi.TagMalloc(game.maxclients * sizeof(game.clients[0]), TAG_GAME);
    globals.num_edicts = game.maxclients + 1;

    // bot match and team deathmatch (g_bot.c); needs game.maxclients
    CTF_Init();
    TA_Init();
    Q3_InitGame();
    SP_Init();
    Bot_Init();

    // Quake 1's progs: a new game starts with no spawn parms and no runes
    Q1VM_GameInit();
}


/*
=================
GetGameAPI

Returns a pointer to the structure with all entry points
and global variables
=================
*/
q_exported game_export_t *GetGameAPI(game_import_t *import)
{
    gi = *import;

    // bots have no connection for these to reach - see g_bot.c
    Bot_WrapImports();

    globals.apiversion = GAME_API_VERSION;
    globals.Init = InitGame;
    globals.Shutdown = ShutdownGame;
    globals.SpawnEntities = SpawnEntities;

    globals.WriteGame = WriteGame;
    globals.ReadGame = ReadGame;
    globals.WriteLevel = WriteLevel;
    globals.ReadLevel = ReadLevel;

    globals.ClientThink = ClientThink;
    globals.ClientConnect = ClientConnect;
    globals.ClientUserinfoChanged = ClientUserinfoChanged;
    globals.ClientDisconnect = ClientDisconnect;
    globals.ClientBegin = ClientBegin;
    globals.ClientCommand = ClientCommand;

    globals.RunFrame = G_RunFrame;
    globals.GetWaterLevel = GetPlayerWaterLevel;
    globals.ServerCommand = ServerCommand;

    globals.edict_size = sizeof(edict_t);

    return &globals;
}

#ifndef GAME_HARD_LINKED
// this is only here so the functions in q_shared.c can link
void Com_LPrintf(print_type_t type, const char *fmt, ...)
{
    va_list     argptr;
    char        text[MAX_STRING_CHARS];

    if (type == PRINT_DEVELOPER) {
        return;
    }

    va_start(argptr, fmt);
    Q_vsnprintf(text, sizeof(text), fmt, argptr);
    va_end(argptr);

    gi.dprintf("%s", text);
}

void Com_Error(error_type_t type, const char *fmt, ...)
{
    va_list     argptr;
    char        text[MAX_STRING_CHARS];

    va_start(argptr, fmt);
    Q_vsnprintf(text, sizeof(text), fmt, argptr);
    va_end(argptr);

    gi.error("%s", text);
}
#endif

//======================================================================


/*
=================
ClientEndServerFrames
=================
*/
void ClientEndServerFrames(void)
{
    int     i;
    edict_t *ent;

    // calc the player views now that all pushing
    // and damage has been added
    for (i = 0 ; i < maxclients->value ; i++) {
        ent = g_edicts + 1 + i;
        if (!ent->inuse || !ent->client)
            continue;
        ClientEndServerFrame(ent);
    }

}

int GetPlayerWaterLevel(void) {
    int     i;
    edict_t* ent;

    // calc the player views now that all pushing
    // and damage has been added
    for (i = 0; i < maxclients->value; i++) {
        ent = g_edicts + 1 + i;
        if (!ent->inuse || !ent->client)
            continue;
        return ent->waterlevel;
    }

    return 0;
}

/*
=================
CreateTargetChangeLevel

Returns the created target changelevel
=================
*/
edict_t *CreateTargetChangeLevel(char *map)
{
    edict_t *ent;

    ent = G_Spawn();
    ent->classname = "target_changelevel";
    if (map != level.nextmap)
        Q_strlcpy(level.nextmap, map, sizeof(level.nextmap));
    ent->map = level.nextmap;
    return ent;
}

/*
=================
EndDMLevel

The timelimit or fraglimit has been exceeded
=================
*/
void EndDMLevel(void)
{
    edict_t     *ent;
    char *s, *t, *f;
    static const char *seps = " ,\n\r";

    // stay on same level flag
    if ((int)dmflags->value & DF_SAME_LEVEL) {
        BeginIntermission(CreateTargetChangeLevel(level.mapname));
        return;
    }

    // see if it's in the map list
    if (*sv_maplist->string) {
        s = strdup(sv_maplist->string);
        f = NULL;
        t = strtok(s, seps);
        while (t != NULL) {
            if (Q_stricmp(t, level.mapname) == 0) {
                // it's in the list, go to the next one
                t = strtok(NULL, seps);
                if (t == NULL) { // end of list, go to first one
                    if (f == NULL) // there isn't a first one, same level
                        BeginIntermission(CreateTargetChangeLevel(level.mapname));
                    else
                        BeginIntermission(CreateTargetChangeLevel(f));
                } else
                    BeginIntermission(CreateTargetChangeLevel(t));
                free(s);
                return;
            }
            if (!f)
                f = t;
            t = strtok(NULL, seps);
        }
        free(s);
    }

    // capture the flag through every game's CTF maps (bot_ctf_mix, g_ctf.c)
    if ((t = (char *)CTF_MixNextMap()) != NULL) {
        BeginIntermission(CreateTargetChangeLevel(t));
        return;
    }

    if (level.nextmap[0]) // go to a specific map
        BeginIntermission(CreateTargetChangeLevel(level.nextmap));
    else {  // search for a changelevel
        ent = G_Find(NULL, FOFS(classname), "target_changelevel");
        if (!ent) {
            // the map designer didn't include a changelevel,
            // so create a fake ent that goes back to the same level
            BeginIntermission(CreateTargetChangeLevel(level.mapname));
            return;
        }
        BeginIntermission(ent);
    }
}


/*
=================
CheckNeedPass
=================
*/
void CheckNeedPass(void)
{
    int need;

    // if password or spectator_password has changed, update needpass
    // as needed
    if (password->modified || spectator_password->modified) {
        password->modified = spectator_password->modified = false;

        need = 0;

        if (*password->string && Q_stricmp(password->string, "none"))
            need |= 1;
        if (*spectator_password->string && Q_stricmp(spectator_password->string, "none"))
            need |= 2;

        gi.cvar_set("needpass", va("%d", need));
    }
}

/*
=================
CheckDMRules
=================
*/
void CheckDMRules(void)
{
    int         i;
    gclient_t   *cl;

    if (level.intermission_framenum)
        return;

    if (!deathmatch->value)
        return;

    // (G_TimeLimit / G_FragLimit: a campaign arena's own, else the cvars - g_sp.c)
    if (G_TimeLimit()) {
        if (level.time >= G_TimeLimit() * 60) {
            gi.bprintf(PRINT_HIGH, "Timelimit hit.\n");
            EndDMLevel();
            return;
        }
    }

    // CTF ends on captures, not frags
    if (G_CTF()) {
        if (CTF_CheckRules())
            EndDMLevel();
        return;
    }

    if (G_FragLimit() && G_TeamPlay()) {
        if (Team_Score(TEAM_RED) >= G_FragLimit() || Team_Score(TEAM_BLUE) >= G_FragLimit()) {
            gi.bprintf(PRINT_HIGH, "Fraglimit hit.\n");
            EndDMLevel();
        }
        return;
    }

    if (G_FragLimit()) {
        for (i = 0 ; i < maxclients->value ; i++) {
            cl = game.clients + i;
            if (!g_edicts[i + 1].inuse)
                continue;

            if (cl->resp.score >= G_FragLimit()) {
                gi.bprintf(PRINT_HIGH, "Fraglimit hit.\n");
                EndDMLevel();
                return;
            }
        }
    }
}


/*
=============
ExitLevel
=============
*/
void ExitLevel(void)
{
    int     i;
    edict_t *ent;
    char    command [256];

    // [rerelease] FADE_OUT: not yet - fade the screen first. G_RunFrame runs
    // the fade and calls back in here once it is over.
    if (level.intermission_fade) {
        level.intermission_fade = false;
        level.intermission_fading = true;
        level.intermission_fade_framenum = level.framenum + 13;    // 1.3 s
        return;
    }

    // a Team Arena skirmish goes back to its menu, not on to a map (g_ta.c)
    if (TA_SkirmishExit()) {
        level.exitintermission = 0;
        return;
    }

    Q_snprintf(command, sizeof(command), "gamemap \"%s\"\n", level.changemap);
    gi.AddCommandString(command);
    level.changemap = NULL;
    level.exitintermission = 0;
    level.intermission_framenum = 0;
    ClientEndServerFrames();

    // [rerelease] CLEAR_INVENTORY on the target_changelevel: wipe the players
    // back to their default loadout. Every MGU unit exit back to mguhub sets
    // this, as does the hub exit to mguboss.
    if (level.intermission_clear) {
        level.intermission_clear = 0;

        for (i = 0 ; i < game.maxclients ; i++) {
            gclient_t   *cl = &game.clients[i];
            char        userinfo[MAX_INFO_STRING];

            // keep the userinfo so the player keeps their name and skin
            memcpy(userinfo, cl->pers.userinfo, sizeof(userinfo));

            memset(&cl->pers, 0, sizeof(cl->pers));
            memset(&cl->resp.coop_respawn, 0, sizeof(cl->resp.coop_respawn));

            memcpy(cl->pers.userinfo, userinfo, sizeof(userinfo));
            memcpy(cl->resp.coop_respawn.userinfo, userinfo, sizeof(userinfo));

            // zero health here trips PutClientInServer into a full
            // InitClientPersistant, which resets power armor, weapon and all
            g_edicts[i + 1].health = 0;
        }
    }

    // [rerelease] a new unit starts its end of unit screen afresh
    if (level.intermission_eou) {
        memset(game.level_entries, 0, sizeof(game.level_entries));
        level.entry = NULL;
        level.intermission_eou = false;
        level.eou_screen = false;
        for (i = 0 ; i < game.maxclients ; i++)
            game.clients[i].showeou = false;
    }

    // clear some things before going to next level
    for (i = 0 ; i < maxclients->value ; i++) {
        ent = g_edicts + 1 + i;
        if (!ent->inuse)
            continue;
        if (ent->health > ent->client->pers.max_health)
            ent->health = ent->client->pers.max_health;
    }

}

/*
================
G_RunFrame

Advances the world by 0.1 seconds
================
*/
void G_RunFrame(void)
{
    int     i;
    edict_t *ent;

    level.framenum++;
    level.time = level.framenum * FRAMETIME;

    // a Quake 1 demo playing back (g_q1demo.c)
    if (Q1Demo_Active()) {
        Q1Demo_RunFrame();
        return;
    }

    // a Quake III demo playing back (g_q3demo.c)
    if (Q3Demo_Active()) {
        Q3Demo_RunFrame();
        return;
    }

    // a Quake 1 level run by its own progs: its physics, its monsters, its
    // players' views (g_q1vm_game.c)
    if (Q1VM_Active()) {
        Q1VM_RunFrame();
        return;
    }

    // choose a client for monsters to target this frame
    AI_SetSightClient();

    // [rerelease] a FADE_OUT level exit (every Quake II 64 exit). KEX's timing:
    // black ramps up over the first second, holds for 0.3 s, then the level
    // changes. The world holds still meanwhile, and nothing else runs - so
    // nothing overwrites the blend before the frame goes out.
    if (level.intermission_fading) {
        if (level.framenum < level.intermission_fade_framenum) {
            float alpha = 1.0f - (level.intermission_fade_framenum - level.framenum - 3) * FRAMETIME;

            alpha = max(0.0f, min(1.0f, alpha));
            for (i = 1; i <= maxclients->value; i++) {
                ent = g_edicts + i;
                if (!ent->inuse || !ent->client)
                    continue;
                ent->client->ps.blend[0] = ent->client->ps.blend[1] = ent->client->ps.blend[2] = 0;
                ent->client->ps.blend[3] = alpha;
            }
        } else {
            level.intermission_fading = false;
            ExitLevel();
        }
        return;
    }

    // exit intermissions

    if (level.exitintermission) {
        ExitLevel();
        return;
    }

    // A monster (alive or dead) is RF_FRAMELERP: the client draws it sliding
    // from s.old_origin to s.origin over the frame, so old_origin has to be
    // where it stood when the frame began. Taking it when the entity's own
    // turn comes round below missed whatever a lower-numbered entity had
    // already done to it - a lift carrying it - and anything riding a lift
    // that runs first jumped the lift's whole 0.1 s of travel at once, ten
    // times a second, while the lift itself glided.
    ent = &g_edicts[0];
    for (i = 0 ; i < globals.num_edicts ; i++, ent++) {
        if (ent->inuse && (ent->s.renderfx & RF_FRAMELERP)) {
            VectorCopy(ent->s.origin, ent->s.old_origin);
            ent->old_origin_framenum = level.framenum;
        }
    }

    // a new frame: the commands that follow (the bots' just below, a player's
    // before the next frame) count their time from its start - where in the
    // frame a Quake III gun fired a missile (Q3W_Think)
    for (i = 1; i <= maxclients->value; i++)
        if (g_edicts[i].inuse && g_edicts[i].client)
            g_edicts[i].client->q3_cmd_msec = 0;

    // bots move now, as a player's own commands arrive before the frame
    Bot_RunFrame();

    //
    // treat each object in turn
    // even the world gets a chance to think
    //
    ent = &g_edicts[0];
    for (i = 0 ; i < globals.num_edicts ; i++, ent++) {
        if (!ent->inuse)
            continue;

        level.current_entity = ent;

        // everything else, and anything spawned since the pass above, as id did
        if (!(ent->s.renderfx & RF_BEAM) && ent->old_origin_framenum != level.framenum)
            VectorCopy(ent->s.origin, ent->s.old_origin);

        // if the ground entity moved, make sure we are still on it
        if ((ent->groundentity) && (ent->groundentity->linkcount != ent->groundentity_linkcount)) {
            ent->groundentity = NULL;
            if (!(ent->flags & (FL_SWIM | FL_FLY)) && (ent->svflags & SVF_MONSTER)) {
                M_CheckGround(ent);
            }
        }

        if (i > 0 && i <= maxclients->value) {
            ClientBeginServerFrame(ent);
            continue;
        }

        G_RunEntity(ent);
    }

    // see if it is time to end a deathmatch
    CheckDMRules();

    // the Quake III campaign's lead and frags-left calls, its podium (g_sp.c)
    SP_RunFrame();

    // Team Arena's HUD state, team info and the bots' voice chats (g_ta.c)
    TA_RunFrame();

    // see if needpass needs updated
    CheckNeedPass();

    // build the playerstate_t structures for all players
    ClientEndServerFrames();

    // [rerelease] the time column of the end of unit screen counts while
    // player 1 is in the level and it is not over
    if (level.entry && !level.intermission_framenum &&
        g_edicts[1].inuse && g_edicts[1].client->pers.connected)
        level.entry->time++;

    // [rerelease] the end of unit table gets its "press any button" line the
    // moment ClientThink starts taking a button press to leave
    if (level.eou_screen && level.framenum == level.intermission_framenum + 5 * BASE_FRAMERATE + 1)
        G_EndOfUnitMessage(true);

    // [Paril-KEX] run monster pains now, so a hit from an entity that thinks
    // after the monster isn't a frame late. monster_think runs it too; the
    // accumulated damage is cleared, so a second call does nothing.
    if (M_RereleaseGame()) {
        ent = &g_edicts[0];
        for (i = 0; i < globals.num_edicts; i++, ent++) {
            if (!ent->inuse || !(ent->svflags & SVF_MONSTER))
                continue;

            M_ProcessPain(ent);
        }
    }
}

