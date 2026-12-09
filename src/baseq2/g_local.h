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
// g_local.h -- local definitions for game module

#include "shared/shared.h"
#include "shared/list.h"

// define GAME_INCLUDE so that game.h does not define the
// short, server-visible gclient_t and edict_t structures,
// because we define the full size ones in this file
#define GAME_INCLUDE2
#include "shared/game.h"

// features this game supports
#define G_FEATURES  (GMF_PROPERINUSE|GMF_WANT_ALL_DISCONNECTS|GMF_ENHANCED_SAVEGAMES)

// the "gameversion" client command will print this plus compile date
#define GAMEVERSION "baseq2"

// protocol bytes that can be directly added to messages
#define svc_muzzleflash     1
#define svc_muzzleflash2    2
// Must match svc_ops_t in inc/common/protocol.h - the game writes these numbers
// straight onto the wire and never sees the engine's enum.
#define svc_muzzleflash3    25
#define svc_temp_entity     3
#define svc_layout          4
#define svc_inventory       5
#define svc_stufftext       11

//==================================================================

// view pitching times
#define DAMAGE_TIME     0.5f
#define FALL_TIME       0.3f


// edict->spawnflags
// these are set with checkboxes on each entity in the map editor
#define SPAWNFLAG_NOT_EASY          0x00000100
#define SPAWNFLAG_NOT_MEDIUM        0x00000200
#define SPAWNFLAG_NOT_HARD          0x00000400
#define SPAWNFLAG_NOT_DEATHMATCH    0x00000800
#define SPAWNFLAG_NOT_COOP          0x00001000
// rerelease additions. COOP_ONLY is the mirror of NOT_COOP: the entity
// exists ONLY in coop. The MGU unit openers use it to swap the drop-pod
// intro for a plain spawn at the landing site.
#define SPAWNFLAG_RESERVED1         0x00002000
#define SPAWNFLAG_COOP_ONLY         0x00004000
#define SPAWNFLAG_RESERVED2         0x00008000

// target_changelevel spawnflags [rerelease]
#define SPAWNFLAG_CHANGELEVEL_CLEAR_INVENTORY   0x00000008
#define SPAWNFLAG_CHANGELEVEL_NO_END_OF_UNIT    0x00000010  // no end of unit screen
#define SPAWNFLAG_CHANGELEVEL_FADE_OUT          0x00000020  // fade to black before leaving (every Quake II 64 exit)
#define SPAWNFLAG_CHANGELEVEL_IMMEDIATE_LEAVE   0x00000040  // ...and no intermission either

// edict->flags
#define FL_FLY                  0x00000001
#define FL_SWIM                 0x00000002  // implied immunity to drowining
#define FL_IMMUNE_LASER         0x00000004
#define FL_INWATER              0x00000008
#define FL_GODMODE              0x00000010
#define FL_NOTARGET             0x00000020
#define FL_IMMUNE_SLIME         0x00000040
#define FL_IMMUNE_LAVA          0x00000080
#define FL_PARTIALGROUND        0x00000100  // not all corners are valid
#define FL_WATERJUMP            0x00000200  // player jumping out of water
#define FL_TEAMSLAVE            0x00000400  // not the first on the team
#define FL_NO_KNOCKBACK         0x00000800
#define FL_POWER_ARMOR          0x00001000  // power armor (if any) is active
#define FL_MECHANICAL           0x00002000  // ROGUE - bleeds sparks, not blood
#define FL_TEAMMASTER           0x00004000  // rerelease - first on the team (G_FindTeams/G_FixTeams)
// [rerelease] FL_NOVISIBLE: never visible to monsters at all (visible() and
// M_CheckAttack refuse it). FL_ALIVE_KNOCKBACK_ONLY replaces FL_NO_KNOCKBACK
// on a dying monster in the rerelease game: the hits of the frame it died on
// still push the body, nothing after that does (see dead_framenum).
#define FL_NOVISIBLE            0x00008000
#define FL_ALIVE_KNOCKBACK_ONLY 0x00010000
// [rerelease] a monster that never moves (the turret): never pathed and never
// nudged out of solid at spawn. Set by stationarymonster_start.
#define FL_STATIONARY           0x00020000
// cheat "give unlimited": the player's ammo is topped up to its max every
// frame (G_RefillUnlimitedAmmo); kept across level changes like god mode
#define FL_UNLIMITED_AMMO       0x00040000
#define FL_FLASHLIGHT          0x00400000  // rerelease - player flashlight is on
#define FL_DISGUISED            0x00800000  // ROGUE - trigger_disguise; monsters do not acquire you
#define FL_DODGE                0x02000000  // rerelease - projectile monsters try to dodge (M_CheckDodge)
#define FL_RESPAWN              0x80000000  // used for item respawning


#define FRAMETIME       0.1f

// memory tags to allow dynamic memory to be cleaned up
#define TAG_GAME    765     // clear when unloading the dll
#define TAG_LEVEL   766     // clear when loading a new level


#define MELEE_DISTANCE  80

// [rerelease] The rerelease measures AI distances as the GAP BETWEEN BOUNDING
// BOXES (range_to), not between origins, and its thresholds are tuned for that:
// 20 is "boxes basically touching". This tree's RANGE_MELEE..RANGE_FAR are
// range() CATEGORY numbers, so the rerelease's distances get their own names.
// MELEE_DISTANCE above stays the classic origin-measured 80; RR_MELEE_DISTANCE
// is the rerelease's box-gap melee reach (fire_hit maps an aim[0] of
// MELEE_DISTANCE onto it in rerelease mode).
#define RR_RANGE_MELEE      20.0f
#define RR_RANGE_NEAR       440.0f
#define RR_RANGE_MID        940.0f
#define RR_MELEE_DISTANCE   50.0f

// the rerelease's MASK_PROJECTILE is MASK_SHOT plus CONTENTS_PROJECTILECLIP,
// which this tree's BSPs do not have
#ifndef MASK_PROJECTILE
#define MASK_PROJECTILE     MASK_SHOT
#endif

#define BODY_QUEUE_SIZE     8

typedef enum {
    DAMAGE_NO,
    DAMAGE_YES,         // will take damage if hit
    DAMAGE_AIM,          // auto targeting recognizes this
	DAMAGE_MAYBE
} damage_t;

typedef enum {
    WEAPON_READY,
    WEAPON_ACTIVATING,
    WEAPON_DROPPING,
    WEAPON_FIRING
} weaponstate_t;

typedef enum {
    AMMO_BULLETS,
    AMMO_SHELLS,
    AMMO_ROCKETS,
    AMMO_GRENADES,
    AMMO_CELLS,
    AMMO_SLUGS,
    // mission-pack ammo types the rerelease maps place. Appended, never
    // inserted: gitem_t->tag is compared by value and lives in savegames.
    AMMO_MAGSLUG,
    AMMO_TESLA,
    AMMO_DISRUPTOR,
    AMMO_TRAP,
    AMMO_FLECHETTES,
    AMMO_PROX,
    // Quake III's Lightning Gun and BFG10K ammo (g_q3weap.c); its other guns
    // share Quake II's bullets, shells, grenades, rockets, slugs and cells
    AMMO_Q3_LIGHTNING,
    AMMO_Q3_BFG,
    // Team Arena's nailgun, prox launcher and chaingun (g_q3weap.c)
    AMMO_Q3_NAILS,
    AMMO_Q3_MINES,
    AMMO_Q3_BELT
} ammo_t;


//deadflag
#define DEAD_NO                 0
#define DEAD_DYING              1
#define DEAD_DEAD               2
#define DEAD_RESPAWNABLE        3

// [rerelease] pathing style - see monsterinfo_t::combat_style
typedef enum {
    COMBAT_UNKNOWN,
    COMBAT_MELEE,       // must get up close or it has no attack at all
    COMBAT_MIXED,       // has both; closes to mid range
    COMBAT_RANGED       // don't bother pathing if we can see the player
} combat_style_t;

//range
#define RANGE_MELEE             0
#define RANGE_NEAR              1
#define RANGE_MID               2
#define RANGE_FAR               3

//gib types
#define GIB_ORGANIC             0
#define GIB_METALLIC            1
// [rerelease] gib flags, OR'd onto the two types above (id's values)
#define GIB_HEAD                4   // ThrowGibs: the monster itself becomes this gib
#define GIB_DEBRIS              8   // explode outwards, no blood trail
#define GIB_SKINNED             16  // keep the monster's skinnum (pain skin)
#define GIB_UPRIGHT             32  // settle upright rather than on its side

//monster ai flags
#define AI_STAND_GROUND         0x00000001
#define AI_TEMP_STAND_GROUND    0x00000002
#define AI_SOUND_TARGET         0x00000004
#define AI_LOST_SIGHT           0x00000008
#define AI_PURSUIT_LAST_SEEN    0x00000010
#define AI_PURSUE_NEXT          0x00000020
#define AI_PURSUE_TEMP          0x00000040
#define AI_HOLD_FRAME           0x00000080
#define AI_GOOD_GUY             0x00000100
#define AI_BRUTAL               0x00000200
#define AI_NOSTEP               0x00000400
#define AI_DUCKED               0x00000800
#define AI_COMBAT_POINT         0x00001000
#define AI_MEDIC                0x00002000
#define AI_RESURRECTING         0x00004000
// Set by target_anger so the monster keeps the enemy it was pointed at.
#define AI_TARGET_ANGER         0x00008000

// ROGUE - runtime-spawned monsters (medic commander, carrier, widow). Rogue's
// own numbering cannot be reused: this tree put AI_TARGET_ANGER at 0x8000,
// where rogue has AI_WALK_WALLS. aiflags is saved as a plain int and never goes
// over the wire, so renumbering here is safe as long as SAVE_VERSION moves.
#define AI_MANUAL_STEERING      0x00010000
#define AI_IGNORE_SHOTS         0x00020000
#define AI_DO_NOT_COUNT         0x00040000  // also set on healed monsters
#define AI_SPAWNED_CARRIER      0x00080000
#define AI_SPAWNED_MEDIC_C      0x00100000
#define AI_SPAWNED_WIDOW        0x00200000
#define AI_SPAWNED_MASK         0x00380000  // catches all three flavours
#define AI_WALK_WALLS           0x00400000  // stalker: may walk on ceilings
// ROGUE. Rogue puts this at 0x80000, which is AI_SPAWNED_CARRIER here - see
// the renumbering note above. Set on a kamikaze flyer heading for its target.
#define AI_CHARGING             0x00800000
// ROGUE/rerelease: mid-sidestep. AI_DUCKED (0x800) above is the crouch; this is
// the strafe. Both are cleared by monster_done_dodge / monster_duck_up.
#define AI_DODGING              0x01000000
// [rerelease] this monster flies on SV_alternate_flystep, a velocity-driven
// hover model, instead of id's teleport-the-bbox flystep. See m_move.c.
#define AI_ALTERNATE_FLY        0x02000000

// ROGUE: not a real AI state - the widow uses it purely as a one-shot
// message from her blocked handler to her attack chooser, meaning "you got
// stuck, strongly prefer spawning stalkers". Set and cleared in the same
// pair of calls, never persistent.
#define AI_BLOCKED              0x04000000

// ROGUE/rerelease: this monster has lost the player and is walking a chain of
// hint_path nodes to try to get back to them. It is a full override of ai_run
// - while it is set the monster steers at monsterinfo.goal_hint and ignores
// its enemy - so every flag that also wants to pick a goal is cleared when it
// goes on. See g_rogue.c.
#define AI_HINT_PATH            0x08000000
// [rerelease] "hack for Makron": this monster's death is not the end of the
// fight, so a target_health_bar watching it must hold its bar instead of
// clearing it. Jorg dies and Makron climbs out of the wreck - without this the
// boss bar blinks out between the two halves.
#define AI_DOUBLE_TROUBLE       0x10000000
// [rerelease] spawned as a corpse (SPAWNFLAG_MONSTER_DEAD): die() must not gib,
// count a kill, or fire deathtarget-style side effects meant for a real death.
#define AI_SPAWNED_DEAD         0x20000000
// [rerelease] this monster is walking a navmesh route this frame - see
// M_NavPathToGoal in m_move.c. Set and cleared every frame by M_MoveToGoal; the
// route itself lives in g_nav.c and is not saved, so a stale bit after a load
// is harmless (it is cleared on the next move).
#define AI_PATHING              0x40000000

// [rerelease] aiflags is a plain int here and the rerelease's 64-bit flag set
// does not fit, so the newer bits live in monsterinfo.aiflags2.
//   AI2_THIRD_EYE           sees in every direction (infront() is skipped);
//                           set with REACHED_HOLD_COMBAT by a "hold"
//                           point_combat, cleared by FoundTarget
//   AI2_FORGET_ENEMY        drop the current enemy on the next ai_checkattack
//   AI2_REACHED_HOLD_COMBAT standing guard at a hold point_combat; ai_run gives
//                           the post up if knocked >160 units off it or out of
//                           sight of it
#define AI2_THIRD_EYE           0x00000001
#define AI2_FORGET_ENEMY        0x00000002
#define AI2_REACHED_HOLD_COMBAT 0x00000004
// this tree only: the gravity this think sets is meant at FULL strength for the
// whole 10 Hz frame - skip the rerelease quarter-blend in SV_Physics_Step. For
// a jump already solved for 10 Hz physics (the berserk's slam leap).
#define AI2_FULL_GRAVITY        0x00000008

// [rerelease] monster spawnflags above the classic byte (g_monster.cpp)
#define SPAWNFLAG_MONSTER_DEAD          0x00010000
#define SPAWNFLAG_MONSTER_SUPER_STEP    0x00020000
#define SPAWNFLAG_MONSTER_NO_DROP       0x00040000
#define SPAWNFLAG_MONSTER_SCENIC        0x00080000

// [rerelease] edict->hackflags bits shared by monsters and path_corners
#define HACKFLAG_ATTACK_PLAYER  1
#define HACKFLAG_END_CUTSCENE   4

//monster attack state
#define AS_STRAIGHT             1
#define AS_SLIDING              2
#define AS_MELEE                3
#define AS_MISSILE              4
// ROGUE - the carrier sets this when it cannot see the player but is angry at
// one anyway, and answers it by opening the hatch and spawning flyers.
#define AS_BLIND                5

// armor types
#define ARMOR_NONE              0
#define ARMOR_JACKET            1
#define ARMOR_COMBAT            2
#define ARMOR_BODY              3
#define ARMOR_SHARD             4

// power armor types
#define POWER_ARMOR_NONE        0
#define POWER_ARMOR_SCREEN      1
#define POWER_ARMOR_SHIELD      2

// handedness values
#define RIGHT_HANDED            0
#define LEFT_HANDED             1
#define CENTER_HANDED           2


// game.serverflags values
#define SFL_CROSS_TRIGGER_1     0x00000001
#define SFL_CROSS_TRIGGER_2     0x00000002
#define SFL_CROSS_TRIGGER_3     0x00000004
#define SFL_CROSS_TRIGGER_4     0x00000008
#define SFL_CROSS_TRIGGER_5     0x00000010
#define SFL_CROSS_TRIGGER_6     0x00000020
#define SFL_CROSS_TRIGGER_7     0x00000040
#define SFL_CROSS_TRIGGER_8     0x00000080
#define SFL_CROSS_TRIGGER_MASK  0x000000ff

// game.cross_unit_flags values [rerelease]
// same trigger bits, but stored separately from serverflags because the
// cross *level* bits are wiped whenever a target_changelevel enters a new
// unit, and cross unit state has to outlive that. spawnflag bits 8-15 are
// reserved by the editor (NOT_EASY and friends), everything else is a trigger.
#define SFL_CROSS_UNIT_MASK     (~0x0000ff00)


// noise types for PlayerNoise
#define PNOISE_SELF             0
#define PNOISE_WEAPON           1
#define PNOISE_IMPACT           2


// edict->movetype values
typedef enum {
    MOVETYPE_NONE,          // never moves
    MOVETYPE_NOCLIP,        // origin and angles change with no interaction
    MOVETYPE_PUSH,          // no clip to world, push on box contact
    MOVETYPE_STOP,          // no clip to world, stops on box contact
	MOVETYPE_EXPLODE,
    MOVETYPE_WALK,          // gravity
    MOVETYPE_STEP,          // gravity, special edge handling
    MOVETYPE_FLY,
    MOVETYPE_TOSS,          // gravity
    
	MOVETYPE_FLYMISSILE,    // extra size to monsters
    MOVETYPE_BOUNCE,
    // Xatrix ion ripper: bounces off walls instead of sticking, and ignores
    // gravity. Keep this last - movetype is stored in savegames by value, so
    // inserting above renumbers every existing entity. DON'T RENUMBER!!!
    MOVETYPE_WALLBOUNCE
} movetype_t;



typedef struct {
    int     base_count;
    int     max_count;
    float   normal_protection;
    float   energy_protection;
    int     armor;
} gitem_armor_t;


// gitem_t->flags
#define IT_WEAPON       1       // use makes active weapon
#define IT_AMMO         2
#define IT_ARMOR        4
#define IT_STAY_COOP    8
#define IT_KEY          16
#define IT_POWERUP      32
#define IT_MELEE        64      // no ammo, never auto-switched away from on empty
#define IT_CTF          128     // a flag or a tech: CTF's, never handed out by `give all`
#define IT_Q3           256     // Quake III's weapons and the two ammo only they use (g_q3weap.c)
#define IT_Q1           512     // Quake's weapons (g_q1weap.c)

// gitem_t->tag of Quake's guns: its impulse numbers (weapons.qc)
enum {
    Q1W_NONE,
    Q1W_AXE,
    Q1W_SHOTGUN,
    Q1W_SUPERSHOTGUN,
    Q1W_NAILGUN,
    Q1W_SUPERNAILGUN,
    Q1W_GRENADE,
    Q1W_ROCKET,
    Q1W_LIGHTNING,
    Q1W_NUM
};

// gitem_t->tag of Quake III's guns: its weapon numbers (bg_public.h weapon_t)
enum {
    Q3W_NONE,
    Q3W_GAUNTLET,
    Q3W_MACHINEGUN,
    Q3W_SHOTGUN,
    Q3W_GRENADE,
    Q3W_ROCKET,
    Q3W_LIGHTNING,
    Q3W_RAILGUN,
    Q3W_PLASMA,
    Q3W_BFG,
    Q3W_GRAPPLE,    // WP_GRAPPLING_HOOK: only with g_q3_grapple
    // Team Arena's three (MISSIONPACK's WP_NAILGUN, WP_PROX_LAUNCHER,
    // WP_CHAINGUN), placed by its maps (g_ta.c); registered only with its
    // data (fs_quake3_ta)
    Q3W_NAILGUN,
    Q3W_PROX,
    Q3W_CHAINGUN,
    Q3W_NUM
};

#define Q3W_FIRST_TA    Q3W_NAILGUN

// Rerelease generic monster spawnflag: the mapper placed this monster off
// the floor deliberately (a ledge, a pipe, mid-air), so do not drop it.
// mgu4m2 puts four gekks on bit 18; without this they land in solid.
#define SPAWNFLAG_MONSTER_NO_DROP   0x00040000

// game-side only: marks a non-monster entity a tesla is allowed to zap.
// Bit 8 is free - the server itself only reads SVF_NOCLIENT/SVF_DEADMONSTER.
#define SVF_DAMAGEABLE  0x00000008

// gitem_t->weapmodel for weapons indicates model index
#define WEAP_BLASTER            1
#define WEAP_SHOTGUN            2
#define WEAP_SUPERSHOTGUN       3
#define WEAP_MACHINEGUN         4
#define WEAP_CHAINGUN           5
#define WEAP_GRENADES           6
#define WEAP_GRENADELAUNCHER    7
#define WEAP_ROCKETLAUNCHER     8
#define WEAP_HYPERBLASTER       9
#define WEAP_RAILGUN            10
#define WEAP_BFG                11
#define WEAP_FLAREGUN           12
// mission-pack weapons placed by the rerelease maps. These index the player
// model's third-person weapon list, which stops at WEAP_BFG for the stock
// male/female models, so they simply show no gun in coop rather than misbehave.
#define WEAP_BOOMER             13
#define WEAP_PHALANX            14
#define WEAP_CHAINFIST          15
#define WEAP_DISRUPTOR          16
#define WEAP_PLASMA             17
#define WEAP_ETFRIFLE           18
#define WEAP_PROXLAUNCHER       19
#define WEAP_GRAPPLE            20      // CTF only: registered by CTF_Precache, after the rest
// Quake III's weapons (g_q3weap.c), registered after the grapple's slot - which
// is held for them when there is no CTF - in Quake III weapon games only
#define WEAP_Q3_GAUNTLET        21
#define WEAP_Q3_MACHINEGUN      22
#define WEAP_Q3_SHOTGUN         23
#define WEAP_Q3_GRENADELAUNCHER 24
#define WEAP_Q3_ROCKETLAUNCHER  25
#define WEAP_Q3_LIGHTNING       26
#define WEAP_Q3_RAILGUN         27
#define WEAP_Q3_PLASMAGUN       28
#define WEAP_Q3_BFG             29
#define WEAP_Q3_GRAPPLE         30      // registered after the BFG10K's (Q3W_Precache)
// Team Arena's, after the grapple's, with its data only
#define WEAP_Q3_NAILGUN         31
#define WEAP_Q3_PROXLAUNCHER    32
#define WEAP_Q3_CHAINGUN        33

typedef struct gitem_s {
    char        *classname; // spawning name
    bool        (*pickup)(struct edict_s *ent, struct edict_s *other);
    void        (*use)(struct edict_s *ent, struct gitem_s *item);
    void        (*drop)(struct edict_s *ent, struct gitem_s *item);
    void        (*weaponthink)(struct edict_s *ent);
    char        *pickup_sound;
    char        *world_model;
    int         world_model_flags;
    char        *view_model;

    // client side info
    char        *icon;
    char        *pickup_name;   // for printing on pickup
    int         count_width;    // number of digits to display by icon

    int         quantity;       // for ammo how much, for weapons how much is used per shot
    char        *ammo;          // for weapons
    int         flags;          // IT_* flags

    int         weapmodel;      // weapon model index (for weapons)

    void        *info;
    int         tag;

    char        *precaches;     // string of all models, sounds, and images this item will use
} gitem_t;



// [rerelease] one row of the end of unit screen: a level of the current unit,
// either visited (pretty_name set) or only seen as the target of one of its
// target_changelevels. Kept in game_locals_t across the unit, and in the
// savegame as a block after the clients - see WriteGame.
#define MAX_LEVELS_PER_UNIT     8

typedef struct {
    char        map_name[MAX_QPATH];    // bsp name
    char        pretty_name[MAX_QPATH]; // level name, empty if never visited
    int         total_secrets;          // these four are set when we leave the level
    int         found_secrets;
    int         total_monsters;
    int         killed_monsters;
    int         time;                   // frames spent in the level
    int         visit_order;            // 1 = first level of the unit
} level_entry_t;

//
// this structure is left intact through an entire game
// it should be initialized at dll load time, and read/written to
// the server.ssv file for savegames
//
typedef struct {
    char        helpmessage1[512];
    char        helpmessage2[512];
    int         helpchanged;    // flash F1 icon if non 0, play sound
    int         help1changed;   // rerelease: announce the primary objective
    int         help2changed;   // rerelease: announce the secondary objective
                                // and increment only if 1, 2, or 3

    gclient_t   *clients;       // [maxclients]

    // can't store spawnpoint in level, because
    // it would get overwritten by the savegame restore
    char        spawnpoint[512];    // needed for coop respawns

    // store latched cvars here that we want to get at often
    int         maxclients;
    int         maxentities;

    // cross level triggers
    int         serverflags;

    // cross unit triggers [rerelease]
    int         cross_unit_flags;

    // items
    int         num_items;

    bool        autosaved;

    // [rerelease] the levels of the current unit, for the end of unit screen
    level_entry_t   level_entries[MAX_LEVELS_PER_UNIT];
} game_locals_t;


//
// this structure is cleared as each map is entered
// it is read/written to the level.sav file for savegames
//
typedef struct {
    int         framenum;
    float       time;

    char        level_name[MAX_QPATH];  // the descriptive name (Outer Base, etc)
    char        mapname[MAX_QPATH];     // the server name (base1, etc)
    char        nextmap[MAX_QPATH];     // go here when fraglimit is hit

    // intermission state
    int         intermission_framenum;  // time the intermission was started
    char        *changemap;
    int         exitintermission;
    // [rerelease] wipe the players' inventory on the way out of this level
    int         intermission_clear;
    // [rerelease] target_camera has already placed the intermission view, so
    // BeginIntermission must not move it to an info_player_intermission.
    int         level_intermission_set;

    // [rerelease] target_healthbar: which bars are currently up. Two, matching
    // the rerelease; the entity itself holds the monster in ->enemy and, once
    // the monster is dead, the "linger" deadline in ->timestamp.
    edict_t     *health_bar_entities[MAX_HEALTH_BARS];

    // [rerelease] switchable dynamic_light state, published as CS_DYNAMICLIGHTS
    int         dynamiclight_count;
    int         dynamiclight_bits;
    float       gravity;            // sv_gravity for this level (worldspawn, target_gravity)
    bool        is_n64;             // rerelease: map lives under q64/ - several entities behave differently
    bool        q3map;              // a Quake III Arena map (sv_map_q3) - see g_q3.c
    bool        q1map;              // a Quake 1 map (sv_map_q1) - see g_q1.c
    int         q3_weapons;         // bot match: 0 Quake II's guns, 1 Quake III's, 2 by player model (g_q3weap.c)
    bool        q1_weapons;         // bot match: Quake's guns for everyone (g_q1weap.c, g_q3_weapons 3)
    bool        q1_by_model;        // bot match by player model: Quake's guns for Quake's Ranger ("quake1/...")
    bool        q3_physics;         // bot match: Quake III's movement and knockback (CS_Q3RULES)
    bool        ta_map;             // a Team Arena map: from baseq3/missionpack (sv_map_q3 2) - g_ta.c
    bool        ta_skirmish;        // ... played as Team Arena's skirmish: ta_skirmish as it loaded - g_ta.c
    int         ta_mode;            // CTF's game: TA_MODE_* (ctf 1-4), 0 when not CTF - g_ta.c
    char        *goals;             // rerelease N64: worldspawn "goals", tab-separated objectives
    int         goal_num;           // index of the current one, advanced by target_goal
    char        *start_items;       // worldspawn "start_items", see Player_GiveStartItems
    bool        instantitems;       // worldspawn "instantitems" (always on for N64 maps)
    int         next_auto_save;     // rerelease target_autosave rate limit

    // rerelease target_poi: where the current objective marker points. The
    // game side picks it; drawing it is the client's job and is not done yet.
    bool        valid_poi;
    vec3_t      current_poi;
    int         current_poi_image;
    int         current_poi_stage;
    edict_t     *current_dynamic_poi;

    // shadow copy of CS_SKYROTATE. There is no gi.get_configstring in this
    // tree, so target_sky cannot read back the half of the value it is not
    // changing - the game has to remember it.
    float       sky_rotate;
    int         sky_autorotate;
    vec3_t      intermission_origin;
    vec3_t      intermission_angle;

    edict_t     *sight_client;  // changed once each frame for coop games

    edict_t     *sight_entity;
    int         sight_entity_framenum;
    edict_t     *sound_entity;
    int         sound_entity_framenum;
    edict_t     *sound2_entity;
    int         sound2_entity_framenum;

    int         pic_health;

    int         total_secrets;
    int         found_secrets;

    int         total_goals;
    int         found_goals;

    int         total_monsters;
    int         killed_monsters;

    edict_t     *current_entity;    // entity running from G_RunFrame
    int         body_que;           // dead bodies

    int         power_cubes;        // ugly necessity for coop

    // [rerelease] most players that have been in this level at once - the
    // coop monster health scale is taken from it (G_Monster_ScaleCoopHealth)
    int         coop_scale_players;

    // [rerelease] end of unit screen. hub_map is the worldspawn key: a hub
    // (mguhub) is not a level of any unit and gets no row. entry is this
    // level's row in game.level_entries, set in ClientBegin. Neither is in the
    // level save; SpawnEntities runs before ReadLevel, and ClientBegin after.
    bool        hub_map;
    level_entry_t   *entry;
    bool        intermission_eou;   // this intermission ends the unit
    bool        eou_screen;         // ...and its table has been sent

    // [rerelease] FADE_OUT on the target_changelevel: ExitLevel first spends
    // 1.3 s taking the screen to black, during which G_RunFrame does nothing
    // else. Not saved - a level is never saved mid-exit.
    bool        intermission_fade;          // this exit fades
    bool        intermission_fading;        // ...and is doing so now
    int         intermission_fade_framenum; // when it is done
} level_locals_t;


// rerelease brush-model animation. The map gives a frame range, a rate in
// milliseconds and a style, plus a second "alternate" set that an entity
// switches to - a func_button runs the alternate range while held down, and
// func_animation toggles between the two each time it is triggered.
//
// s.frame on a brush model selects a stage of the texture's animation chain
// (the "+0name"/"+1name" convention), which the path tracer already honours -
// see animate_material() in shader/vertex_buffer.h and mi->frame in
// refresh/vkpt/main.c. So this is purely game-side.
//
// The rate is kept in milliseconds as authored and converted to server frames
// at use, by BModelAnimFrames(). This tree runs at BASE_FRAMERATE (10 Hz), so
// the finest rate representable is 100 ms: 20 of the shipped buttons ask for
// 50 ms and run at half the intended speed. Everything else the maps use
// (150/192/200/300/400/500/1000 ms) rounds to within a frame.
typedef enum {
    BMODEL_ANIM_FORWARDS = 0,
    BMODEL_ANIM_BACKWARDS,
    BMODEL_ANIM_RANDOM
} bmodel_anim_style_t;

typedef struct {
    bool        enabled;        // set when the map supplied a frame range

    int         start, end;
    int         style;
    int         speed;          // MILLISECONDS, exactly as the map authored it
    int         nowrap;         // spawn-parsed, so int not bool (no F_BOOL)

    int         alt_start, alt_end;
    int         alt_style;
    int         alt_speed;
    int         alt_nowrap;     // ditto

    // runtime
    bool        alternate;              // which set is wanted
    bool        currently_alternate;    // which set is running
    int         next_framenum;
} bmodel_anim_t;

// spawn_temp_t is only used to hold entity field values that
// can be set from the editor, but aren't actualy present
// in edict_t during gameplay
typedef struct {
    // world vars
    char        *sky;
    float       skyrotate;
    int         skyautorotate;
    vec3_t      skyaxis;
    char        *nextmap;

    int         lip;
    int         distance;
    int         height;
    char        *noise;
    // [rerelease] per-entity move sounds for func_door / func_button /
    // func_plat. An EMPTY string is meaningful and means "silent" - mgu6m3's
    // stone doors set noise_start "" so only the grind and the thud play - so
    // these must be told apart from the key being absent, which is why they are
    // pointers and not copied strings.
    char        *noise_start;
    char        *noise_middle;
    char        *noise_end;
    float       pausetime;
    char        *item;
    char        *gravity;

    float       minyaw;
    float       maxyaw;
    float       minpitch;
    float       maxpitch;

    // target_sky has to tell "key absent" from "key set to 0" - mgu3m1
    // explicitly stops the sky with skyrotate 0 / skyautorotate 0, which a
    // plain zero test would read as "not specified". Set in ED_ParseEdict.
    int         keys_specified;

    // ROGUE/rerelease - the medic commander's summon list, e.g.
    // "monster_soldier_lasergun 1;monster_soldier_hypergun 2". Rogue hardcoded
    // this; every MGU commander overrides it, so the key has to be read.
    char        *reinforcements;
    float       health_multiplier;
    char        *image;             // rerelease target_poi compass icon
    char        *goals;             // rerelease misc_player_mannequin weapon
    float       radius;             // rerelease func_eye detection radius
    int         fade_start_dist;    // rerelease misc_flare
    int         fade_end_dist;
    char        *start_items;       // rerelease worldspawn: "classname [count];..." given on spawn
    int         instantitems;       // rerelease worldspawn: powerups activate on pickup
    int         hub_map;            // rerelease worldspawn: a hub, not part of any unit
    char        *style_on;          // rerelease light: lightstyle digit/string when on/off
    char        *style_off;

    // Quake III Arena (g_q3.c)
    int         notfree;            // not in free for all
    int         notteam;            // not in the team games
    int         notsingle;
    char        *gametype;          // Team Arena's game type list
    int         notta;              // not on Team Arena's maps (g_ta.c)
    char        *model2;            // an md3 drawn with a brush entity
    float       phase;              // func_bobbing / func_pendulum, 0..1
    char        *music;             // worldspawn: "intro.wav [loop.wav]"
    int         nobots;             // info_player_deathmatch: not for bots
    int         nohumans;           // ... not for players

    // Quake 1 (g_q1.c)
    vec3_t      mangle;             // info_intermission's view angles
    vec3_t      dest, dest2;        // MG1's func_bob: the offsets it swings through (g_q1.c)
} spawn_temp_t;

// a Quake III info_player_deathmatch's flags, kept in its spawnflags by
// g_q3.c - above any bit Quake II's spawning reads
#define Q3_SPOT_INITIAL     0x10000     // the host's first spawn (spawnflag 1)
#define Q3_SPOT_NOBOTS      0x20000
#define Q3_SPOT_NOHUMANS    0x40000

#define SPAWNKEY_SKY            1
#define SPAWNKEY_SKYROTATE      2
#define SPAWNKEY_SKYAUTOROTATE  4
#define SPAWNKEY_SKYAXIS        8
#define SPAWNKEY_EFFECTS        16
#define SPAWNKEY_RENDERFX       32
// rerelease st.was_key_specified() equivalents for edict fields whose 0 is meaningful
#define SPAWNKEY_ANGLE          64      // InitTrigger: explicit "angle" "0" is +X
#define SPAWNKEY_ANGLES         128
#define SPAWNKEY_DMG            256     // func_rotating: explicit "dmg" "0" means harmless
#define SPAWNKEY_POWER_ARMOR_TYPE   512 // gladb/brain: explicit 0 means "no power armor"
#define SPAWNKEY_POWER_ARMOR_POWER  1024


typedef struct {
    // fixed data
    vec3_t      start_origin;
    vec3_t      start_angles;
    vec3_t      end_origin;
    vec3_t      end_angles;

    int         sound_start;
    int         sound_middle;
    int         sound_end;

    float       accel;
    float       speed;
    float       decel;
    float       distance;

    float       wait;

    // [rerelease] func_door_rotating SAFE_OPEN: the swing away from the activator
    vec3_t      end_angles_reversed;
    bool        reversing;

    // state data
    int         state;
    vec3_t      dir;
    float       current_speed;
    float       move_speed;
    float       next_speed;
    float       remaining_distance;
    float       decel_distance;
    void        (*endfunc)(edict_t *);

    // [rerelease] where Move_Calc is heading, so Move_Final and
    // Think_AccelMove can measure what is really left once the mover has been
    // blocked (SV_Physics_Pusher no longer delays its think, Update 1). Not
    // saved, to keep the save format: a move loaded mid-flight has
    // dest_valid false and finishes on the classic bookkeeping.
    vec3_t      dest;
    bool        dest_valid;
} moveinfo_t;


typedef struct {
    void    (*aifunc)(edict_t *self, float dist);
    float   dist;
    void    (*thinkfunc)(edict_t *self);
} mframe_t;

typedef struct {
    int         firstframe;
    int         lastframe;
    mframe_t    *frame;
    void        (*endfunc)(edict_t *self);
    // [rerelease] how much of each frame's distance ai_charge turns into a
    // sideways step while the monster is AS_SLIDING. Optional fifth
    // initializer; 0 (left out) means no strafing during this move, which is
    // what every rerelease move but a couple of run-and-gun ones uses.
    float       sidestep_scale;
} mmove_t;

// ROGUE - one entry of a monster's summon list. `classname` is a level-tagged
// string; mins/maxs are cached from a throwaway spawn so the summon can test
// whether the body actually fits before committing to it.
#define MAX_REINFORCEMENTS      5   // summoned at once; also the number of
                                    // standing positions around the commander
#define MAX_REINFORCEMENT_TYPES 8   // distinct entries in the summon list

typedef struct {
    char        *classname;
    int         strength;
    vec3_t      mins;
    vec3_t      maxs;
} reinforcement_t;

typedef struct {
    mmove_t     *currentmove;
    int         aiflags;
    int         nextframe;
    float       scale;

    void        (*stand)(edict_t *self);
    void        (*idle)(edict_t *self);
    void        (*search)(edict_t *self);
    void        (*walk)(edict_t *self);
    void        (*run)(edict_t *self);
    // `tr` is the trace of the incoming shot (may be NULL) and `gravity` marks
// an arcing projectile - you cannot duck under a grenade, so ducking is
// suppressed for those. Both come from the rerelease; widened from the
// classic 3-argument form when the duck/sidestep system was ported.
    void        (*dodge)(edict_t *self, edict_t *other, float eta, trace_t *tr, bool gravity);
    void        (*attack)(edict_t *self);
    void        (*melee)(edict_t *self);
    void        (*sight)(edict_t *self, edict_t *other);
    bool        (*checkattack)(edict_t *self);
    // ROGUE/rerelease: called from SV_NewChaseDir when the monster cannot step
    // in any useful direction.  Returning true means it handled the block
    // itself - by jumping, or by triggering a plat - and must not be moved or
    // turned this frame.
    bool        (*blocked)(edict_t *self, float dist);

    // ROGUE/rerelease DUCK + SIDESTEP system, driven by M_MonsterDodge().
    // `duck` is asked to start a crouch and returns whether it took it;
    // `unduck` stands back up; `sidestep` is the strafe-out-of-the-way move and
    // likewise reports whether it started. A monster may implement either, both
    // or neither - M_MonsterDodge checks which are present.
    bool        (*duck)(edict_t *self, float eta);
    void        (*unduck)(edict_t *self);
    bool        (*sidestep)(edict_t *self);

    // How tall this monster is when standing. monster_duck_down shrinks maxs[2]
    // to base_height - 32 and monster_duck_up restores it, so it has to be
    // captured at spawn before anything ducks.
    float       base_height;

    int         duck_wait_framenum;     // hold the crouch until this frame
    int         next_duck_framenum;     // earliest frame it may duck again
    int         dodge_framenum;         // earliest frame it may sidestep again

    int         pause_framenum;
    int         attack_finished;
    // rerelease: earliest frame a melee monster may swing again.  The berserk
    // uses it so a run-attack swing does not chain straight into a standing one.
    int         melee_debounce_framenum;

    vec3_t      saved_goal;
    int         search_framenum;
    int         trail_framenum;
    vec3_t      last_sighting;
    int         attack_state;

    // ROGUE/rerelease BLINDFIRE: shooting at where the enemy was last known to
    // be, through a wall, rather than standing there doing nothing.  Only
    // monsters that opt in with `blindfire` do it.
    //
    // blind_fire_target is the aim point - the last sighting, nudged slightly
    // BACKWARDS along the enemy's velocity, because a player who ran out of
    // sight is usually still moving the same way.
    //
    // blind_fire_delay ACCUMULATES: each blind shot pushes the next one further
    // out, so a monster that never reacquires you gives up rather than shelling
    // the wall forever.  It is reset to 0 every time the enemy is actually
    // seen, and once it passes 20 seconds the monster stops trying.
    bool        blindfire;
    int         blind_fire_delay;       // in frames, added to trail_framenum
    vec3_t      blind_fire_target;
    int         lefty;
    int         idle_framenum;
    int         linkcount;

    int         power_armor_type;
    int         power_armor_power;

    // ROGUE: the widow MIRRORS the player's powerups onto herself, so that
    // picking up a quad in her arena does not trivialise the fight - on the
    // harder skills she quads (or doubles) her own damage for the same
    // window, and takes a power shield with it. Framenums, 0 = inactive.
    int         quad_framenum;
    int         double_framenum;
    int         invincible_framenum;

    // ROGUE/rerelease: the jump system.  drop_height / jump_height are how far
    // down or up this monster will accept a jump for; 0 disables that
    // direction.  jump_framenum is both the "do not try again yet" cooldown and
    // the watchdog that ends a jump that never lands.
    bool        can_jump;
    float       drop_height;
    float       jump_height;
    int         jump_framenum;

    // [rerelease] the anti-wedge state in SV_movestep.  When a step barely
    // moves the monster, it re-aims ideal_yaw along the plane it hit and takes
    // the frame instead of failing; bump_framenum stops that firing every
    // frame, and bad_move_framenum marks "this direction is no good for a bit".
    //
    // These are NOT nav-mesh fields, whatever their names suggest - they live
    // entirely inside SV_movestep and need no pathing data at all.
    int         bump_framenum;
    int         bad_move_framenum;
    int         random_change_framenum;

    // [rerelease] the medic healing bookkeeping.  `healer` is the medic that
    // has claimed this corpse - rogue overloaded `owner` for that, which in
    // this tree is also the projectile owner and the ED_CallSpawn parent, so
    // id gave it a dedicated field and so do we.
    //
    // badMedic1/2 are medics that have GIVEN UP on this monster.  Without them
    // a medic that cannot reach a corpse re-targets the same corpse forever.
    // medicTries is the per-medic attempt counter behind that.
    edict_t     *healer;
    edict_t     *badMedic1;
    edict_t     *badMedic2;
    int         medicTries;

    // [rerelease] `fire_wait` - how long a monster HOLDS ITS TRIGGER DOWN.
    // This tree used to fold it into pause_framenum, which is also the
    // ai_stand pause AND (via monster_duck_down) the duck hold, so an infantry
    // that dodged mid-burst had its firing window overwritten by the duck
    // timer.  id keeps all three apart and so do we now.
    int         fire_framenum;

    // ROGUE - runtime monster spawning (medic commander; carrier and widow use
    // the same machinery). `strength` is the slot cost, so a commander with 3
    // slots can summon three light soldiers or one gladiator.
    reinforcement_t reinforcements[MAX_REINFORCEMENT_TYPES];
    int         num_reinforcements;
    int         chosen_reinforcements[MAX_REINFORCEMENTS];  // -1 == unused
    int         num_chosen_reinforcements;
    int         monster_slots;
    int         monster_used;
    edict_t     *commander;         // who summoned me

    /*
    [rerelease] THE ALTERNATE FLY SYSTEM (flyer, floater, hover).

    id's flying monsters do not really fly: SV_movestep walks the bbox to a new
    origin and clamps its height against the enemy, so they slide about on
    rails.  The rerelease replaces that with a velocity model - the monster
    picks a point to hover at RELATIVE to its enemy, accelerates towards it,
    turns by slerping its heading, and slows as it arrives.  That is what makes
    them circle and bank instead of tracking straight in.

    All of these are only read when AI_ALTERNATE_FLY is set.

      fly_speed             top speed, units/sec.  Rate-independent.
      fly_acceleration      speed change per THINK.  See monster_fly_setup:
                            the rerelease's numbers are per engine tick and it
                            runs at 20 or 40hz (p_weapon.cpp gates the quick
                            weapon switch on exactly those), where this tree is
                            10hz, so they are scaled on the way in.
      fly_min/max_distance  how far out the hover point is picked.
      fly_ideal_position    that point.  Relative to the enemy unless pinned.
      fly_position_time     re-pick the hover point once past this frame.
      fly_buzzard           orbit anywhere on the sphere, not just the level
                            band around the enemy.  fly_above is the top half.
      fly_pinned            fly_ideal_position is a WORLD point, not relative -
                            the flyer's dive-and-hold.
      fly_thrusters         head straight in at full speed and turn harder;
                            the melee approach.
      fly_recovery_*        a random escape heading, held for a second, used
                            when the wanted direction leads into water.
    */
    float       fly_max_distance;
    float       fly_min_distance;
    float       fly_acceleration;
    float       fly_speed;
    vec3_t      fly_ideal_position;
    int         fly_position_time;      // framenum
    bool        fly_buzzard;
    bool        fly_above;
    bool        fly_pinned;
    bool        fly_thrusters;
    int         fly_recovery_framenum;
    vec3_t      fly_recovery_dir;

    // ROGUE hint paths (g_rogue.c).  goal_hint is the node on the chain that
    // the monster is ultimately trying to reach - the one nearest its enemy -
    // as opposed to movetarget, which is only the next node along.
    // last_hint_framenum throttles the search, which walks every hint_path on
    // the map and is far too expensive to run every frame.
    edict_t     *goal_hint;
    int         last_hint_framenum;

    // [rerelease] ORDINARY armour worn by a monster, as opposed to the power
    // screen/shield in power_armor_*. Exactly one monster in the rerelease has
    // any - the turret, with 50 combat - and CheckArmor() spends it the same
    // way it spends a player's.
    int         armor_type;     // an armour item index, 0 for none
    int         armor_power;

    // [rerelease] called when the monster's ground contact changes, so a
    // monster with unusual gravity can right itself. Only the stalker needs
    // it: one that leaves the ceiling keeps its inverted gravity and floats
    // away upwards forever.
    void        (*physics_change)(edict_t *self);

    // [rerelease] how this monster wants to be PATHED, not how it fights.
    // g_nav.c reads it to decide whether to run the navmesh while the enemy
    // is in plain sight: a melee monster has to close the distance or it can
    // do nothing at all, while a ranged one is happy to stand and shoot.
    // Derived in monster_start() when a spawn function leaves it UNKNOWN.
    combat_style_t combat_style;

    // [rerelease] shared AI state (g_ai.cpp / g_combat.cpp / g_monster.cpp).
    // All *_framenum are absolute frame numbers.
    int         aiflags2;               // AI2_* above
    edict_t     *last_player_enemy;     // ROGUE: who to go back to after a tesla
    bool        close_sight_tripped;    // sight sound already played for this enemy
    bool        had_visibility;         // has seen its enemy at least once (blindfire gate)
    int         checkattack_framenum;   // checkattack throttle (100 ms = every frame here)
    int         strafe_check_framenum;  // flyers hold a strafe/straight choice until this
    int         react_to_damage_framenum;   // M_ReactToDamage debounce, 3-5 s
    int         surprise_framenum;      // frame the surprise double damage was given
    int         base_health;            // coop health scaling
    int         health_scaling;
    // pain deferral (M_ProcessPain): every hit of a frame is summed and pain()
    // runs once, from monster_think, with the total
    int         damage_blood;
    int         damage_knockback;
    edict_t     *damage_attacker;
    int         damage_mod;
} monsterinfo_t;



extern  game_locals_t   game;
extern  level_locals_t  level;
extern  game_import_t   gi;
extern  game_export_t   globals;
extern  spawn_temp_t    st;

extern  int sm_meat_index;
extern  int snd_fry;

//extern  int jacket_armor_index;
//extern  int combat_armor_index;
//extern  int body_armor_index;


// means of death
#define MOD_UNKNOWN         0
#define MOD_BLASTER         1
#define MOD_SHOTGUN         2
#define MOD_SSHOTGUN        3
#define MOD_MACHINEGUN      4
#define MOD_CHAINGUN        5
#define MOD_GRENADE         6
#define MOD_G_SPLASH        7
#define MOD_ROCKET          8
#define MOD_R_SPLASH        9
#define MOD_HYPERBLASTER    10
#define MOD_RAILGUN         11
#define MOD_BFG_LASER       12
#define MOD_BFG_BLAST       13
#define MOD_BFG_EFFECT      14
#define MOD_HANDGRENADE     15
#define MOD_HG_SPLASH       16
#define MOD_WATER           17
#define MOD_SLIME           18
#define MOD_LAVA            19
#define MOD_CRUSH           20
#define MOD_TELEFRAG        21
#define MOD_FALLING         22
#define MOD_SUICIDE         23
#define MOD_HELD_GRENADE    24
#define MOD_EXPLOSIVE       25
#define MOD_BARREL          26
#define MOD_BOMB            27
#define MOD_EXIT            28
#define MOD_SPLASH          29
#define MOD_TARGET_LASER    30
#define MOD_TRIGGER_HURT    31
#define MOD_HIT             32
#define MOD_TARGET_BLASTER  33
// Private spawnflag bit on a live monster_fire_dabeam beam entity: it is the
// owner's beam2, not its beam. The beam is spawned at runtime and never comes
// from a map, so this cannot collide with mapper-set spawnflags.
#define SPAWNFLAG_DABEAM_SECONDARY  0x00000001

// monster_fire_dabeam kinds - which owner update function re-aims the beam
#define DABEAM_SOLDIER      1
#define DABEAM_BRAIN_R      2
#define DABEAM_BRAIN_L      3
#define DABEAM_GUARDIAN     4
#define DABEAM_FIXBOT       5

#define MOD_RIPPER          34
#define MOD_BLUEBLASTER     35
#define MOD_PHALANX         36
// xatrix numbers this 36; 36 is already PHALANX here, so it takes the free 37
#define MOD_BRAINTENTACLE   37
#define MOD_GEKK            38
// rogue's own numbering is kept so the two sources stay comparable
#define MOD_TRAP            39
#define MOD_CHAINFIST       40
#define MOD_DISINTEGRATOR   41
// rogue's own number; 42 happened to be free here so the two match
#define MOD_ETF_RIFLE       42
#define MOD_BLASTER2        43
#define MOD_HEATBEAM        44
#define MOD_TESLA           45
#define MOD_PROX            46
#define MOD_NUKE            47
#define MOD_VENGEANCE_SPHERE 48
#define MOD_HUNTER_SPHERE   49
#define MOD_DEFENDER_SPHERE 50
#define MOD_TRACKER         51
#define MOD_DOPPLE_EXPLODE  53
#define MOD_DOPPLE_VENGEANCE 54
#define MOD_DOPPLE_HUNTER   55
#define MOD_GRAPPLE         56
// Quake III's weapons (g_q3weap.c)
#define MOD_Q3_GAUNTLET     60
#define MOD_Q3_MACHINEGUN   61
#define MOD_Q3_SHOTGUN      62
#define MOD_Q3_GRENADE      63
#define MOD_Q3_G_SPLASH     64
#define MOD_Q3_ROCKET       65
#define MOD_Q3_R_SPLASH     66
#define MOD_Q3_PLASMA       67
#define MOD_Q3_P_SPLASH     68
#define MOD_Q3_RAILGUN      69
#define MOD_Q3_LIGHTNING    70
#define MOD_Q3_BFG          71
#define MOD_Q3_BFG_SPLASH   72
// Quake's weapons (g_q1weap.c)
#define MOD_Q1_AXE          73
#define MOD_Q1_SHOTGUN      74
#define MOD_Q1_SSHOTGUN     75
#define MOD_Q1_NAIL         76
#define MOD_Q1_SNAIL        77
#define MOD_Q1_GRENADE      78
#define MOD_Q1_G_SPLASH     79
#define MOD_Q1_ROCKET       80
#define MOD_Q1_R_SPLASH     81
#define MOD_Q1_LIGHTNING    82
#define MOD_Q1_DISCHARGE    83
// Team Arena's (g_q3weap.c, g_ta.c)
#define MOD_TA_NAIL         84
#define MOD_TA_CHAINGUN     85
#define MOD_TA_PROX         86
#define MOD_TA_KAMIKAZE     87
#define MOD_TA_JUICED       88      // a prox mine stuck on someone invulnerable
#define MOD_FRIENDLY_FIRE   0x8000000

extern  int meansOfDeath;


extern  edict_t         *g_edicts;

#define FOFS(x) q_offsetof(edict_t, x)
#define STOFS(x) q_offsetof(spawn_temp_t, x)
#define LLOFS(x) q_offsetof(level_locals_t, x)
#define GLOFS(x) q_offsetof(game_locals_t, x)
#define CLOFS(x) q_offsetof(gclient_t, x)

#define random()    frand()
#define crandom()   crand()

extern  cvar_t  *maxentities;
extern  cvar_t  *deathmatch;
extern  cvar_t  *coop;
extern  cvar_t  *dmflags;
extern  cvar_t  *skill;
extern  cvar_t  *fraglimit;
extern  cvar_t  *timelimit;
extern  cvar_t  *password;
extern  cvar_t  *spectator_password;
extern  cvar_t  *needpass;
extern  cvar_t  *g_select_empty;
extern  cvar_t  *g_debug_monster_paths;
extern  cvar_t  *dedicated;
extern  cvar_t  *cl_md5_models;
extern  cvar_t  *nomonsters;
extern  cvar_t  *aimfix;

extern  cvar_t  *filterban;

extern  cvar_t  *sv_gravity;
extern  cvar_t  *sv_maxvelocity;

extern  cvar_t  *gun_x, *gun_y, *gun_z;
extern  cvar_t  *sv_rollspeed;
// ROGUE disruptor: how hard the shell keeps shoving its victim away each
// think while the bubble lasts. 0 restores rogue's single impact impulse.
extern  cvar_t  *g_tracker_drag;
extern  cvar_t  *g_tracker_lift;
// g_phys.c - traced move of one entity by `push`, honouring geometry.
trace_t SV_PushEntity(edict_t *ent, vec3_t push);
extern  cvar_t  *sv_rollangle;

extern  cvar_t  *run_pitch;
extern  cvar_t  *run_roll;
extern  cvar_t  *bob_up;
extern  cvar_t  *bob_pitch;
extern  cvar_t  *bob_roll;

extern  cvar_t  *sv_cheats;
extern  cvar_t  *maxclients;
extern  cvar_t  *maxspectators;

extern  cvar_t  *flood_msgs;
extern  cvar_t  *flood_persecond;
extern  cvar_t  *flood_waitdelay;

extern  cvar_t  *sv_maplist;

extern  cvar_t  *sv_features;

extern  cvar_t  *sv_flaregun;

// See g_main.c. Guarded against a NULL cvar so anything that runs before
// InitGame (or a stray call from a tool build) reads as "off" rather than
// crashing.
extern  cvar_t  *g_ludicrous_gibs;
extern  cvar_t  *g_duck_hitbox;
extern  cvar_t  *g_no_janitor;
#define LUDICROUS_GIBS()    (g_ludicrous_gibs && g_ludicrous_gibs->value)

// Do gibs, heads and debris stay where they land for the rest of the level?
//
// SEPARATE FROM LUDICROUS_GIBS ON PURPOSE. That cvar bundles four unrelated
// things: permanence, double scatter, several times the chunk count, and - the
// expensive one - a non-diminishing blood trail on every gib, which with the
// path-traced blood droplets is one to two orders of magnitude more blood than
// the classic trail. Wanting the mess to stay put is not the same as wanting ten
// times as much of it, and until now there was no way to ask for only the first.
//
// g_no_janitor grants permanence alone. Ludicrous gibs still implies it, so that
// setting behaves exactly as it always did.
#define KEEP_GIBS()         (LUDICROUS_GIBS() || (g_no_janitor && g_no_janitor->value))

// rerelease weapon handling. Both are id's own cvar names and defaults, but
// they only take effect in the rerelease game - stock baseq2 keeps 1997
// weapon timing. See WeaponSwitchQuick() / WeaponSwitchInstant() in p_weapon.c.
extern  cvar_t  *g_quick_weapon_switch;
extern  cvar_t  *g_instant_weapon_switch;

#define world   (&g_edicts[0])

// item spawnflags
#define ITEM_TRIGGER_SPAWN      0x00000001
#define ITEM_NO_TOUCH           0x00000002
// 6 bits reserved for editor flags
// 8 bits used as power cube id bits for coop games
#define DROPPED_ITEM            0x00010000
#define DROPPED_PLAYER_ITEM     0x00020000
#define ITEM_TARGETS_USED       0x00040000

//
// fields are needed for spawning from the entity string
// and saving / loading games
//
typedef enum {
    F_BAD,
    F_BYTE,
    F_SHORT,
    F_INT,
    F_BOOL,
    F_FLOAT,
    F_LSTRING,          // string on disk, pointer in memory, TAG_LEVEL
    F_GSTRING,          // string on disk, pointer in memory, TAG_GAME
    F_ZSTRING,          // string on disk, string in memory
    F_VECTOR,
    F_ANGLEHACK,
    F_RGBA,             // rerelease "R G B A", 0..255 or 0..1, packed into an int
    F_EDICT,            // index on disk, pointer in memory
    F_ITEM,             // index on disk, pointer in memory
    F_CLIENT,           // index on disk, pointer in memory
    F_FUNCTION,
    F_POINTER,
    F_IGNORE,

    F_FRAMETIME,        // speciality for savegame compatibility: float on disk, converted to framenum
    F_INT16             // int in memory, 16-bit short on disk: ps.pmove.origin, widened to
                        // 32 bits for maps past +-4096 (Team Arena's mpterra*). Saves keep the
                        // old layout; ClientEndServerFrame rebuilds it from s.origin each frame
} fieldtype_t;

extern  gitem_t itemlist[];

//
// g_cmds.c
//
void Cmd_Help_f(edict_t *ent);
void Cmd_Score_f(edict_t *ent);

//
// g_items.c
//
void PrecacheItem(gitem_t *it);
void G_PrecacheInventoryItems(void);
void InitItems(void);
extern int weapon_cycle[MAX_ITEMS];
extern int weapon_cycle_pos[MAX_ITEMS];
extern int weapon_cycle_count;
void SetItemNames(void);
gitem_t *FindItem(char *pickup_name);
gitem_t *FindItemByClassname(char *classname);
#define ITEM_INDEX(x) ((x)-itemlist)
edict_t *Drop_Item(edict_t *ent, gitem_t *item);
void SetRespawn(edict_t *ent, float delay);
void ChangeWeapon(edict_t *ent);
bool G_AutoSwitch(edict_t *ent);   // p_weapon.c: cl_autoswitch, may a pickup raise a gun
void SpawnItem(edict_t *ent, gitem_t *item);
void Think_Weapon(edict_t *ent);
int ArmorIndex(edict_t *ent);
int PowerArmorType(edict_t *ent);
gitem_t *GetItemByIndex(int index);
bool Add_Ammo(edict_t *ent, gitem_t *item, int count);
void G_RefillUnlimitedAmmo(edict_t *ent);
void Touch_Item(edict_t *ent, edict_t *other, cplane_t *plane, csurface_t *surf);

//
// g_utils.c
//
bool    KillBox(edict_t *ent);
bool    KillBoxBrush(edict_t *ent, bool exact);    // rerelease KillBox for brush models (g_utils.c)
void    G_CommitN64Goal(void);          // g_target.c: current N64 objective -> help computer

// [Paril-KEX] G_FixStuckObject: nudge an object spawned inside solid back out.
// Ported from G_FixStuckObject_Generic in src/rerelease/p_move.cpp.
typedef enum {
    STUCK_NO_GOOD_POSITION,
    STUCK_FIXED,
    STUCK_GOOD_POSITION
} stuck_result_t;

stuck_result_t G_FixStuckObject(edict_t *self, vec3_t check, int mask);
void    G_ProjectSource(const vec3_t point, const vec3_t distance, const vec3_t forward, const vec3_t right, vec3_t result);
void    G_ProjectSource2(const vec3_t point, const vec3_t distance, const vec3_t forward, const vec3_t right, const vec3_t up, vec3_t result);
int     CountPlayers(void);
edict_t *G_Find(edict_t *from, int fieldofs, char *match);
edict_t *findradius(edict_t *from, vec3_t org, float rad);
edict_t *G_PickTarget(char *targetname);
void    G_UseTargets(edict_t *ent, edict_t *activator);
void    G_SetMovedir(vec3_t angles, vec3_t movedir);
void    P_ToggleFlashlight(edict_t *ent, bool state);
void    InitTrigger(edict_t *self);

void    G_InitEdict(edict_t *e);
edict_t *G_Spawn(void);
void    G_FreeEdict(edict_t *e);

void    G_TouchTriggers(edict_t *ent);
void    G_TouchSolids(edict_t *ent);

char    *G_CopyString(char *in);

float   *tv(float x, float y, float z);

float vectoyaw(vec3_t vec);
void vectoangles(vec3_t vec, vec3_t angles);

//
// g_combat.c
//
bool OnSameTeam(edict_t *ent1, edict_t *ent2);
bool CanDamage(edict_t *targ, edict_t *inflictor);
void T_Damage(edict_t *targ, edict_t *inflictor, edict_t *attacker, const vec3_t dir, vec3_t point, const vec3_t normal, int damage, int knockback, int dflags, int mod);
void T_RadiusDamage(edict_t *inflictor, edict_t *attacker, float damage, edict_t *ignore, float radius, int mod);
// rogue's A-M bomb blast: no line-of-sight trace, and a flat-kill inner zone.
void T_RadiusNukeDamage(edict_t *inflictor, edict_t *attacker, float damage, edict_t *ignore, float radius, int mod);
// Defined in g_combat.c and used there without a prototype until the prox mine
// needed it. It returns BOOL - without this declaration a caller in another
// translation unit assumes int and reads a full register, so the byte-wide
// return comes back with garbage in the high bits and the test can go true at
// random. That would have made prox mines refuse to arm.
bool CheckTeamDamage(edict_t *targ, edict_t *attacker);

// damage flags
#define DAMAGE_RADIUS           0x00000001  // damage was indirect
#define DAMAGE_NO_ARMOR         0x00000002  // armour does not protect from this damage
#define DAMAGE_ENERGY           0x00000004  // damage is from an energy based weapon
#define DAMAGE_NO_KNOCKBACK     0x00000008  // do not affect velocity, just view angles
#define DAMAGE_BULLET           0x00000010  // damage is from a bullet (used for ricochets)
#define DAMAGE_NO_PROTECTION    0x00000020  // armor, shields, invulnerability, and godmode have no effect
#define DAMAGE_DESTROY_ARMOR    0x00000040  // damage is done to armor *and* health (chainfist)
// ROGUE - skips ORDINARY armor but power armor still applies. The mirror of
// DAMAGE_NO_POWER_ARMOR. The ETF rifle's flechettes use it.
#define DAMAGE_NO_REG_ARMOR     0x00000080
#define DAMAGE_NO_POWER_ARMOR   0x00000100  // damage skips power armor (disruptor)
// Team Arena's kamikaze: teammates are hurt whatever the friendly fire rule
// (Quake III's DAMAGE_NO_TEAM_PROTECTION, g_ta.c)
#define DAMAGE_NO_TEAM_PROTECTION 0x00000200

#define DEFAULT_BULLET_HSPREAD  300
#define DEFAULT_BULLET_VSPREAD  500
#define DEFAULT_SHOTGUN_HSPREAD 1000
#define DEFAULT_SHOTGUN_VSPREAD 500
#define DEFAULT_DEATHMATCH_SHOTGUN_COUNT    12
#define DEFAULT_SHOTGUN_COUNT   12
#define DEFAULT_SSHOTGUN_COUNT  20

//
// g_monster.c
//
void monster_fire_bullet(edict_t *self, vec3_t start, vec3_t dir, int damage, int kick, int hspread, int vspread, int flashtype);
void monster_fire_shotgun(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int hspread, int vspread, int count, int flashtype);
void monster_fire_blaster(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, int flashtype, int effect);
void monster_fire_flechette(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, int flashtype);
void monster_fire_blaster2(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, int flashtype, int effect);
void monster_fire_hyper_blaster(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, int flashtype, int effect);
void monster_fire_ionripper(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, int flashtype, int effect);
void monster_fire_blueblaster(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, int flashtype, int effect);
void monster_fire_dabeam(edict_t *self, int damage, bool secondary, int kind, int param);
void dabeam_update(edict_t *self, bool damage);
void dabeam_think(edict_t *self);
void soldierh_laser_update(edict_t *laser);
void brain_eye_laser_update(edict_t *laser, bool left);
void guardian_fire_update(edict_t *laser);
void fixbot_laser_update(edict_t *laser);
void monster_fire_grenade(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed, int flashtype);
// [rerelease] the reference's monster_fire_grenade: right_adjust/up_adjust
// replace the classic fixed 200 +-10 up / +-10 right throw (up_adjust is scaled
// by level gravity / 800). g_monster.c.
void monster_fire_grenade_ex(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed,
                             int flashtype, float right_adjust, float up_adjust);
void monster_fire_rocket(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, int flashtype);
void monster_fire_railgun(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int flashtype);
void monster_fire_heatbeam(edict_t *self, vec3_t start, vec3_t dir, vec3_t offset, int damage, int kick, int flashtype);
void monster_fire_tracker(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, edict_t *enemy, int flashtype);
void monster_fire_bfg(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed, int kick, float damage_radius, int flashtype);
void M_droptofloor(edict_t *ent);
void monster_think(edict_t *self);
void walkmonster_start(edict_t *self);
void swimmonster_start(edict_t *self);
void flymonster_start(edict_t *self);
void AttackFinished(edict_t *self, float time);
void monster_death_use(edict_t *self);
void M_FireHealthTarget(edict_t *self);
// [rerelease] target_laser: draw as a lightning bolt, not a straight laser.
// Added long after the original colour flags and overrides them.
#define SPAWNFLAG_LASER_LIGHTNING   0x10000

bool M_RereleaseAnims(void);
void monster_footstep(edict_t *self);
bool M_RereleaseGame(void);

// [rerelease] a mover's three sounds, honouring the map's noise_start /
// noise_middle / noise_end overrides. g_func.c.
void G_SetMoveinfoSounds(edict_t *self, const char *default_start,
                         const char *default_mid, const char *default_end);

// func_plat / func_door moveinfo.state.  These used to be private to g_func.c;
// blocked_checkplat needs them too.
#define STATE_TOP           0
#define STATE_BOTTOM        1
#define STATE_UP            2
#define STATE_DOWN          3

// ROGUE/rerelease jump-and-plat aids, used from monsterinfo.blocked handlers
typedef enum {
    NO_JUMP,
    JUMP_TURN,
    JUMP_JUMP_UP,
    JUMP_JUMP_DOWN
} blocked_jump_result_t;

// AI range measurement, = range_to: the rerelease's box gap in rerelease mode;
// classic is origin relative (box-relative for SCALED entities). g_ai.c.
float M_RangeBetween(edict_t *self, edict_t *other);
// [rerelease] distance between two entities for AI purposes: the box gap in the
// rerelease game (compare against RR_RANGE_*), M_RangeBetween's classic origin
// measure otherwise. range() and M_RangeBetween both go through it.
float range_to(edict_t *self, edict_t *other);
float M_DistanceBetweenBoxes(const vec3_t amin, const vec3_t amax, const vec3_t bmin, const vec3_t bmax);
bool M_BoxesIntersect(const vec3_t amin, const vec3_t amax, const vec3_t bmin, const vec3_t bmax);
void M_ClosestPointToBox(const vec3_t p, const vec3_t bmin, const vec3_t bmax, vec3_t out);
// [rerelease] no pain ANIMATION while ducked or heading for a combat point, and
// none at all on nightmare unless it was the chainfist. Pain callbacks get the
// means of death through the meansOfDeath global, so pass that. The callback
// still runs (and plays its sound) - it decides the animation with this.
bool M_ShouldReactToPain(edict_t *self, int mod);
void M_UpdateDuckBox(edict_t *self);
bool M_DuckCrouchTop(edict_t *self, float *top);
void M_ProcessPain(edict_t *e);
// [rerelease] blindfire aim: the target, or 20 units either side of it, if the
// line is clear for at least half its length. out_dir is normalised.
bool M_AdjustBlindfireTarget(edict_t *self, const vec3_t start, const vec3_t target,
                             const vec3_t right, vec3_t out_dir);
void G_Monster_ScaleCoopHealth(edict_t *self);
void G_Monster_CheckCoopHealthScaling(void);
void M_UpdateBlindFireTarget(edict_t *self);
void M_SetDamageSkin(edict_t *self);

bool face_wall(edict_t *self);
bool blocked_checkplat(edict_t *self, float dist);
blocked_jump_result_t blocked_checkjump(edict_t *self, float dist);
void monster_jump_start(edict_t *self);
bool monster_jump_finished(edict_t *self);
bool SV_movestep(edict_t *ent, vec3_t move, bool relink);
bool ai_check_move(edict_t *self, float dist);
// spherical interpolation, both unit length; falls back to a lerp when the two
// are almost parallel.  Lives in g_weapon.c beside the heat-seeker that needed
// it first; the alternate fly system steers with it too.
void VectorSlerp(vec3_t from, vec3_t to, float frac, vec3_t out);
// [rerelease] opt this monster into SV_alternate_flystep.  accel is the
// rerelease's own per-tick number and is scaled to this tree's 10hz here.
// FLY_TICK_SCALE is how many of their ticks fit in one of our thinks; anything
// in SV_alternate_flystep that is applied once per call has to account for it.
#define FLY_TICK_SCALE  4.0f    // their 40hz tick against this tree's 10hz think
void monster_fly_setup(edict_t *self, float speed, float accel, float min_dist, float max_dist);
void stationarymonster_start(edict_t *self);
void stationarymonster_start_go(edict_t *self);
void stationarymonster_triggered_start(edict_t *self);
void stationarymonster_triggered_spawn(edict_t *self);
void stationarymonster_triggered_spawn_use(edict_t *self, edict_t *other, edict_t *activator);
void M_CatagorizePosition(edict_t *ent);
void M_SetEffects(edict_t *ent);

// [rerelease] the medic's heal bookkeeping - m_medic.c.  cleanupHealTarget
// releases a patient (clears the healer claim, restores takedamage and drops
// AI_RESURRECTING); abortHeal is the medic's own give-up path.
void cleanupHealTarget(edict_t *ent);
void abortHeal(edict_t *self, bool change_frame, bool gib, bool mark);
int  ClipVelocity(vec3_t in, vec3_t normal, vec3_t out, float overbounce);   // g_phys.c
void T_SlamRadiusDamage(vec3_t point, edict_t *inflictor, edict_t *attacker,
                        float damage, float kick, edict_t *ignore, float radius, int mod);
// ROGUE/rerelease monster aiming helpers, see g_monster.c
void M_ProjectFlashSource(edict_t *self, const vec3_t offset, const vec3_t forward, const vec3_t right, vec3_t result);
bool M_CheckClearShot(edict_t *self, const vec3_t offset, vec3_t start);
bool M_CalculatePitchToFire(edict_t *self, const vec3_t target, const vec3_t start,
                            vec3_t aim, float speed, float time_remaining,
                            bool mortar, bool destroy_on_touch);
// ROGUE/rerelease duck + sidestep, see g_monster.c
void monster_done_dodge(edict_t *self);
void monster_duck_down(edict_t *self);
void monster_duck_hold(edict_t *self);
void monster_duck_up(edict_t *self);
void M_MonsterDodge(edict_t *self, edict_t *attacker, float eta, trace_t *tr, bool gravity);
void M_WorldEffects(edict_t *ent);
bool M_CheckAttack(edict_t *self);
bool M_CheckAttack_Base(edict_t *self, float stand_ground_chance, float melee_chance,
                        float near_chance, float mid_chance, float far_chance,
                        float strafe_scalar);
void M_FlyCheck(edict_t *self);
void M_CheckGround(edict_t *ent);
bool SV_CloseEnough(edict_t *ent, edict_t *goal, float dist);  // m_move.c
// boss death effects shared by the bosses, m_supertank.c
void BossExplodeTick(edict_t *self);
void BossGib(edict_t *self);

//
// g_misc.c
//
void ThrowHead(edict_t *self, char *gibname, int damage, int type);
void ThrowGibACID(edict_t *self, char *gibname, int damage, int type);
void ThrowHeadACID(edict_t *self, char *gibname, int damage, int type);
void ThrowClientHead(edict_t *self, int damage);
edict_t *ThrowGib(edict_t *self, char *gibname, int damage, int type);

// [rerelease] a monster's gib burst as data, as id's ThrowGibs takes it.
// count 0 means 1; scale 0 means 1. The GIB_HEAD entry must come LAST, since
// it turns the monster itself into that gib and every other gib is placed
// from the monster's bounding box.
typedef struct {
    int         count;
    const char  *gibname;
    int         type;
    float       scale;
} gib_def_t;

void ThrowGibs(edict_t *self, int damage, const gib_def_t *gibs, int num_gibs);
void PrecacheGibs(const gib_def_t *gibs, int num_gibs);
#define THROW_GIBS(self, damage, list) ThrowGibs(self, damage, list, (int)(sizeof(list) / sizeof(list[0])))
#define PRECACHE_GIBS(list) PrecacheGibs(list, (int)(sizeof(list) / sizeof(list[0])))
// The LUDICROUS_GIBS() set. Every call site is already inside a gate, but
// without these declarations each one compiled implicitly - nothing was
// checking the argument types, and MSVC warned C4013 in 17 monster files.
void ThrowGibRail(edict_t *self, char *gibname, int damage, int type);
void ThrowGibDisposible(edict_t *self, char *gibname, int damage, int type);
void ThrowHeadDisposible(edict_t *self, char *gibname, int damage, int type);
void ThrowGibNoExplode(edict_t *self, char *gibname, int damage, int type);
qboolean InflictorGibExplosion(edict_t *inflictor, edict_t *self);
void BecomeExplosion1(edict_t *self);

#define CLOCK_MESSAGE_SIZE  16
void func_clock_think(edict_t *self);
void func_clock_use(edict_t *self, edict_t *other, edict_t *activator);

//
// g_target.c
//
int cross_trigger_delay(float delay);

//
// g_ai.c
//
void AI_SetSightClient(void);

void ai_stand(edict_t *self, float dist);
void ai_move(edict_t *self, float dist);
void ai_walk(edict_t *self, float dist);
void ai_turn(edict_t *self, float dist);
void ai_run(edict_t *self, float dist);
void ai_charge(edict_t *self, float dist);
int range(edict_t *self, edict_t *other);

void FoundTarget(edict_t *self);
void HuntTarget(edict_t *self);

// ROGUE hint paths - g_rogue.c
extern int hint_paths_present;
bool monsterlost_checkhint(edict_t *self);
void hintpath_stop(edict_t *self);
void InitHintPaths(void);
bool infront(edict_t *self, edict_t *other);
bool inback(edict_t *self, edict_t *other);
bool below(edict_t *self, edict_t *other);
float realrange(edict_t *self, edict_t *other);
float vectoyaw2(vec3_t vec);
void PredictAim(edict_t *target, vec3_t start, float bolt_speed, bool eye_height,
                float offset, vec3_t aimdir, vec3_t aimpoint);
bool visible(edict_t *self, edict_t *other);
// [rerelease] visible(self, other, through_glass). visible() above is the
// rerelease default, through_glass = true.
bool visible_ex(edict_t *self, edict_t *other, bool through_glass);
// [rerelease] PredictAim with the shooter, which the rerelease's blocked-line
// check needs to trace from. PredictAim() is this with self = NULL.
void PredictAimEx(edict_t *self, edict_t *target, vec3_t start, float bolt_speed, bool eye_height,
                  float offset, vec3_t aimdir, vec3_t aimpoint);
bool FacingIdeal(edict_t *self);
// [rerelease] a random live player this monster can see, or NULL
edict_t *AI_GetSightClient(edict_t *self);

//
// g_weapon.c
//
void ThrowDebris(edict_t *self, char *modelname, float speed, vec3_t origin);
bool fire_hit(edict_t *self, vec3_t aim, int damage, int kick);
void fire_bullet(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int hspread, int vspread, int mod);
void fire_shotgun(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick, int hspread, int vspread, int count, int mod);
void fire_blaster(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed, int effect, bool hyper);
void fire_flechette(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, int kick);

// rogue's ETF rifle. fire_flechette already existed here for the gun commander,
// so the gun itself is only the item plus this think.
void Weapon_ETF_Rifle(edict_t *ent);

// ROGUE POWER SPHERES (g_sphere.c). The spawnflags double as the sphere's
// type and the HUD reads them back off the entity, so they live in the
// entity's spawnflags rather than a field of their own. DOPPLEGANGER sits far
// away from the type bits so it can be ORed onto any of them.
#define SPHERE_DEFENDER         0x0001
#define SPHERE_HUNTER           0x0002
#define SPHERE_VENGEANCE        0x0004
#define SPHERE_DOPPLEGANGER     0x10000
#define SPHERE_TYPE             (SPHERE_DEFENDER | SPHERE_HUNTER | SPHERE_VENGEANCE)

// All of these must stay NON-static so genptr.py can reach them for the
// savegame pointer table.
void sphere_think_explode(edict_t *self);
void sphere_explode(edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point);
void sphere_if_idle_die(edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point);
void vengeance_touch(edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf);
void hunter_touch(edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf);
void hunter_pain(edict_t *self, edict_t *other, float kick, int damage);
void defender_pain(edict_t *self, edict_t *other, float kick, int damage);
void vengeance_pain(edict_t *self, edict_t *other, float kick, int damage);
void defender_think(edict_t *self);
void hunter_think(edict_t *self);
void vengeance_think(edict_t *self);
edict_t *Sphere_Spawn(edict_t *owner, int spawnflags);
void Own_Sphere(edict_t *self, edict_t *sphere);
void Defender_Launch(edict_t *self);
void Hunter_Launch(edict_t *self);
void Vengeance_Launch(edict_t *self);
void Use_Defender(edict_t *ent, gitem_t *item);
void Use_Hunter(edict_t *ent, gitem_t *item);
void Use_Vengeance(edict_t *ent, gitem_t *item);

// ROGUE DOPPELGANGER (g_rogue_items.c). Non-static for genptr.py.
void doppleganger_die(edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point);
void doppleganger_pain(edict_t *self, edict_t *other, float kick, int damage);
void doppleganger_timeout(edict_t *self);
void body_think(edict_t *self);
void fire_doppleganger(edict_t *ent, vec3_t start, vec3_t aimdir);
void Use_Doppleganger(edict_t *ent, gitem_t *item);
bool Pickup_Doppleganger(edict_t *ent, edict_t *other);

// ROGUE ONE-OFF ENTITIES (g_rogue.c). Non-static for genptr.py.
void target_killplayers_use(edict_t *self, edict_t *other, edict_t *activator);
void blacklight_think(edict_t *self);
void trigger_disguise_touch(edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf);
void trigger_disguise_use(edict_t *self, edict_t *other, edict_t *activator);

// NAVIGATION MESH (g_nav.c). The rerelease's own navmeshes, loaded per level,
// and this tree's stand-in for the engine's gi.GetPathToGoal.
void Nav_Load(const char *mapname);
void Nav_Free(void);
bool Nav_Loaded(void);
int  Nav_NearestNode(const vec3_t point, float max_dist);
int  Nav_FindPath(int from, int to, int *out, int max_out);
int  Nav_PathToPoint(const vec3_t from, const vec3_t to, int *out, int max_out);

// What a mover can do, so a route is not planned over a jump it cannot make.
// NULL caps anywhere below means "no limits".
typedef struct {
    float   jump_height;    // tallest climb it will take; 0 = cannot climb
    float   drop_height;    // longest drop it will take; 0 = cannot drop
    bool    player;         // a bot: take every link a player can (see
                            // Nav_PrepareForBots) and ignore the two above
} nav_caps_t;

// What a player does to take one link of a route (g_nav.c, for the bots)
typedef enum {
    NAV_STEP_WALK,          // walk to the next node
    NAV_STEP_DROP,          // walk off a ledge
    NAV_STEP_JUMP,          // jump: onto a ledge, over a barrier, across a gap
    NAV_STEP_ELEVATOR,      // ride a lift or climb a ladder
    NAV_STEP_TELEPORT,      // walk onto a teleporter pad
    NAV_STEP_BLOCKED        // not for players (rocket jumps and the like)
} nav_step_t;

void        Nav_PrepareForBots(void);
int         Nav_NumNodes(void);
bool        Nav_IsGenerated(void);
int         Nav_RouteFor(edict_t *self, const vec3_t goal, int *out, int max_out, float *length);
nav_step_t  Nav_StepKind(int a, int b, vec3_t start, vec3_t end);
bool        Nav_BodyCanReach(edict_t *self, const vec3_t point);

int  Nav_FindPathCaps(int from, int to, const nav_caps_t *caps, int *out, int max_out);
int  Nav_PathToPointCaps(const vec3_t from, const vec3_t to, const nav_caps_t *caps,
                         int *out, int max_out);
bool Nav_NodeOrigin(int node, vec3_t out);
void Cmd_Nav_f(edict_t *ent);
void Nav_ClearPursuit(void);
void Nav_ClearCombat(void);

// [rerelease] PathReturnCode, trimmed to what this tree produces. Everything
// after NAV_PATH_START_ERRORS is a failure, exactly as in the rerelease.
typedef enum {
    NAV_PATH_REACHED_GOAL,      // on the goal's node; walk straight at it
    NAV_PATH_TRAVERSAL,         // next leg is a jump/drop: first = take-off, second = landing
    NAV_PATH_IN_PROGRESS,       // walking; first = next point, second = the one after
    NAV_PATH_START_ERRORS,
    NAV_PATH_NO_NAV,            // no navmesh for this map
    NAV_PATH_NO_START_NODE,
    NAV_PATH_NO_GOAL_NODE,
    NAV_PATH_NO_PATH
} nav_path_code_t;

// [rerelease] PathInfo
typedef struct {
    vec3_t          first_move_point;
    vec3_t          second_move_point;
    nav_path_code_t code;
} nav_path_t;

// [rerelease] the monsterinfo nav fields (nav_path, nav_path_cache_time,
// path_blocked_counter, path_wait_time). Kept in g_nav.c by entity number
// rather than in monsterinfo so there is nothing new to save.
typedef struct {
    nav_path_t  path;
    int         cache_framenum;     // re-query no later than this
    float       blocked_time;       // seconds; give the route up past a limit
    int         wait_framenum;      // do not try the mesh again until this

    // [rerelease] AI_TEMP_MELEE_COMBAT and its bookkeeping: a monster that
    // keeps failing to step while it can see its enemy paths to them for a
    // few seconds as if it were melee-only. See SV_NewChaseDir.
    bool        temp_melee;
    int         move_block_counter;
    int         move_block_change_framenum;
} nav_monster_t;

nav_monster_t *Nav_MonsterState(edict_t *ent);
void Nav_ResetMonster(edict_t *ent);
bool Nav_MonsterCanPath(edict_t *self);
bool Nav_PointReached(const edict_t *self, const vec3_t point);
bool Nav_GetPathToGoal(edict_t *self, const vec3_t goal, const nav_caps_t *caps,
                       nav_path_t *out);
extern int hint_paths_present;

// Rerelease compass (g_rerelease.c) - points at level.current_poi.
void Use_Compass(edict_t *ent, gitem_t *item);
// how many breadcrumb points one TE_POI_PATH carries; a longer route is
// subsampled down to this rather than split across packets
#define POI_PATH_MAX    16

// how long the objective marker stays on screen, in tenths of a second. The
// breadcrumb trail is shorter lived, but that end of it is the client's call
// (POI_TRAIL_TIME) since nothing about it needs to reach the server.
#define POI_MARKER_TENTHS   150

// how far apart the breadcrumbs are laid along the route; the rerelease asks
// its pathfinder for a point every 64 units, and this is the same figure
#define POI_PATH_SPACING    64.0f

// breadcrumbs nearer than this to the player are dropped - they are behind
// them or under their feet, and would only read as "go back the way you came"
#define POI_PATH_MIN_DIST   96.0f

// how far below a navmesh node to look for the floor to sit a breadcrumb on
#define POI_DROP_MAX        256.0f

// ROGUE POWERUPS (g_rogue_items.c).
void Use_IR(edict_t *ent, gitem_t *item);
void Use_Invisibility(edict_t *ent, gitem_t *item);

// ROGUE A-M BOMB (g_rogue_items.c). Non-static for genptr.py.
void Nuke_Quake(edict_t *self);
void nuke_die(edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point);
void Nuke_Think(edict_t *ent);
void nuke_bounce(edict_t *ent, edict_t *other, cplane_t *plane, csurface_t *surf);
void fire_nuke(edict_t *self, vec3_t start, vec3_t aimdir, int speed, int damage_modifier);
void Use_Nuke(edict_t *ent, gitem_t *item);

// rogue's prox launcher. The mine's whole lifecycle lives in g_weapon.c; these
// must stay NON-static so genptr.py can reach them for the savegame table.
void fire_prox(edict_t *self, vec3_t start, vec3_t aimdir, int prox_damage_multiplier, int speed);
void Prox_Explode(edict_t *ent);
void prox_die(edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point);
void Prox_Field_Touch(edict_t *ent, edict_t *other, cplane_t *plane, csurface_t *surf);
void prox_seek(edict_t *ent);
void prox_open(edict_t *ent);
void prox_land(edict_t *ent, edict_t *other, cplane_t *plane, csurface_t *surf);
void Prox_Think(edict_t *self);
void Weapon_ProxLauncher(edict_t *ent);
void fire_blaster2(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed, int effect, bool hyper);
void fire_ionripper(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed, int effect);
void fire_blueblaster(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed, int effect);
void fire_plasma(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, float damage_radius, int radius_damage);
void fire_player_melee(edict_t *self, vec3_t start, vec3_t aim, int reach, int damage, int kick, int quiet, int mod);
// rogue's plasma beam. Named fire_heatbeam, not fire_heat, to match the
// rerelease - fire_heat below is xatrix's heat-seeking rocket, a different
// weapon entirely.
void fire_heatbeam(edict_t *self, vec3_t start, vec3_t aimdir, vec3_t offset, int damage, int kick, bool monster);

// xatrix/rerelease heat-seeking rocket. turn_fraction is how far it slews
// toward its target each frame, 0.075 to 0.15 in the shipping maps.
void fire_heat(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed,
               float damage_radius, int radius_damage, float turn_fraction);
void monster_fire_heat(edict_t *self, vec3_t start, vec3_t dir, int damage,
                       int speed, int flashtype, float turn_fraction);
void fire_tesla(edict_t *self, vec3_t start, vec3_t aimdir, int damage_mult, int speed);
void fire_tracker(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, edict_t *enemy);
void fire_trap(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed, float timer, float damage_radius, bool held);
void SP_item_foodcube(edict_t *self);
void ionripper_sparks(edict_t *self);
void ionripper_touch(edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf);
void fire_grenade(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed, float timer, float damage_radius);
// [rerelease] fire_grenade(self, start, dir, damage, speed, timer, radius,
// right_adjust, up_adjust, monster). `monster` only picks the monster
// grenade's random spin; this tree has no separate player grenade model/think.
void fire_grenade_ex(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed, float timer,
                     float damage_radius, float right_adjust, float up_adjust, bool monster);
void fire_grenade2(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int speed, float timer, float damage_radius, bool held);
void fire_rocket(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, float damage_radius, int radius_damage);
void fire_rail(edict_t *self, vec3_t start, vec3_t aimdir, int damage, int kick);
void fire_bfg(edict_t *self, vec3_t start, vec3_t dir, int damage, int speed, float damage_radius);

//
// g_localize.c        rerelease $localized_string keys
//
void L10N_Init(void);
void L10N_Shutdown(void);
const char *L10N_Resolve(const char *value, char *out, size_t outsize);
void L10N_Format(char *out, size_t outsize, const char *key, const char *fallback, const char *arg);
void G_PlayerNotifyGoal(edict_t *player);
void target_poi_use(edict_t *ent, edict_t *other, edict_t *activator);

//
// g_spawn.c
//
void ED_CallSpawn(edict_t *ent);
char *ED_NewString(const char *string);

//
// g_spawnmonster.c        ROGUE - runtime monster spawning
//
void DetermineBBox(char *classname, vec3_t mins, vec3_t maxs);
edict_t *CreateMonster(vec3_t origin, vec3_t angles, char *classname);
edict_t *CreateGroundMonster(vec3_t origin, vec3_t angles, vec3_t entMins, vec3_t entMaxs, char *classname, int height);
bool CheckSpawnPoint(vec3_t origin, vec3_t mins, vec3_t maxs);
bool CheckGroundSpawnPoint(vec3_t origin, vec3_t entMins, vec3_t entMaxs, float height, float gravity);
bool FindSpawnPoint(vec3_t startpoint, vec3_t mins, vec3_t maxs, vec3_t spawnpoint, float maxMoveUp);
bool FindSpawnPointEx(vec3_t startpoint, vec3_t mins, vec3_t maxs, vec3_t spawnpoint, float maxMoveUp, bool drop);
edict_t *CreateFlyMonster(vec3_t origin, vec3_t angles, vec3_t mins, vec3_t maxs, char *classname);
void SpawnGrow_Spawn(vec3_t startpos, int size);
void spawngrow_think(edict_t *self);
edict_t *PickCoopTarget(edict_t *self);
void M_SetupReinforcements(edict_t *self, const char *reinforcements);
int M_PickReinforcements(edict_t *self, int max_slots);
int M_SlotsLeft(edict_t *self);

//
// g_ptrail.c
//
void PlayerTrail_Init(void);
void PlayerTrail_Add(vec3_t spot);
void PlayerTrail_New(vec3_t spot);
edict_t *PlayerTrail_PickFirst(edict_t *self);
edict_t *PlayerTrail_PickNext(edict_t *self);
edict_t *PlayerTrail_LastSpot(void);

//
// g_client.c
//
void respawn(edict_t *ent);
void BeginIntermission(edict_t *targ);
void PutClientInServer(edict_t *ent);
void InitClientPersistant(gclient_t *client);
void InitClientResp(gclient_t *client);
void InitBodyQue(void);
void ClientBeginServerFrame(edict_t *ent);

//
// g_player.c
//
void player_pain(edict_t *self, edict_t *other, float kick, int damage);
void player_die(edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point);

//
// p_client.c, the game's entry points - g_bot.c drives its bots through them
//
qboolean ClientConnect(edict_t *ent, char *userinfo);
void ClientBegin(edict_t *ent);
void ClientThink(edict_t *ent, usercmd_t *ucmd);
void ClientDisconnect(edict_t *ent);
void ClientUserinfoChanged(edict_t *ent, char *userinfo);

//
// g_bot.c
//
#define TEAM_NONE   0
#define TEAM_RED    1
#define TEAM_BLUE   2

extern  cvar_t  *teamplay;

bool G_TeamPlay(void);
bool Team_NoFriendlyFire(void);
const char *Team_Name(int team);
int  Team_Score(int team);
void Team_Assign(edict_t *ent);
const char *Team_Skin(edict_t *ent, const char *skin);
const char *Team_DemoSkin(const char *skin, int team, const char *team_name);
void Team_Command(edict_t *ent);

//
// g_q3.c - Quake III Arena maps (level.q3map)
//
extern  cvar_t  *g_q3_items;
extern  cvar_t  *g_q3_kit;
extern  cvar_t  *g_q3_weapons;
extern  cvar_t  *g_q3_grapple;  // Quake III's grappling hook in the spawn kit (g_q3weap.c)
extern  cvar_t  *g_q3_physics;

void Q3_InitGame(void);
void Q3_LevelRules(void);
bool Q3_ItemRules(void);
void Q3_SpawnEntity(edict_t *ent);
void Q3_LevelStart(void);
int  Q3_SoundIndex(const char *name);
void Q3_TeleportPlayer(edict_t *player, const vec3_t origin, const vec3_t angles);
bool Q3_JumpPadLanding(edict_t *pad, vec3_t out);
void q3_teleport_touch(edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf);
void q3_jumppad_touch(edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf);

//
// g_q1.c - Quake 1 maps (level.q1map)
//
void Q1_SpawnEntity(edict_t *ent);
void Q1_LinkDoors(void);
int  Q1_SoundIndex(const char *name);
void q1_teleport_touch(edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf);
void q1_teleport_use(edict_t *self, edict_t *other, edict_t *activator);

//
// g_q1vm*.c - Quake 1's own progs.dat, run on its maps out of deathmatch
// (the rest is in g_q1vm.h)
//
bool Q1VM_Active(void);
void Q1VM_GameInit(void);
bool Q1VM_SpawnEntities(const char *mapname, const char *entities);
void Q1VM_RunFrame(void);
void Q1VM_ClientBegin(edict_t *ent);
void Q1VM_ClientDisconnect(edict_t *ent);
void Q1VM_ClientThink(edict_t *ent, usercmd_t *cmd);
bool Q1VM_ClientCommand(edict_t *ent);
bool Q1VM_ServerCommand(const char *cmd);
void Q1VM_WriteLevel(const char *filename);
void Q1VM_ReadLevel(const char *filename);
void QC_FreeProgs(void);

//
// g_q1demo.c - a Quake 1 demo (.dem) played back on its map (the engine's
// q1demo command, for the attract loop)
//
bool Q1Demo_Active(void);
bool Q1Demo_SpawnEntities(const char *mapname, const char *entities);
void Q1Demo_RunFrame(void);
void Q1Demo_ClientBegin(edict_t *ent);
void Q1Demo_ClientDisconnect(edict_t *ent);

//
// g_q3demo.c - a Quake III demo (protocol 48, .dm_48) played back on its map
// (the engine's q3demo command: Team Arena's, for the attract loop)
//
bool Q3Demo_Active(void);
bool Q3Demo_Live(void);         // ...a Quake III server joined (client/q3live.c)
void Q3Demo_ClientThink(edict_t *ent, usercmd_t *ucmd);
void Q3Demo_ClientCommand(edict_t *ent);
void Q3Demo_SpawnEntities(const char *mapname);
void Q3Demo_LevelStart(void);
void Q3Demo_RunFrame(void);
void Q3Demo_ClientBegin(edict_t *ent);
void Q3Demo_ClientDisconnect(edict_t *ent);

bool Pickup_Q3Powerup(edict_t *ent, edict_t *other);
bool Pickup_Q3Holdable(edict_t *ent, edict_t *other);
void Use_Q3Medkit(edict_t *ent, gitem_t *item);
void Use_Q3Teleporter(edict_t *ent, gitem_t *item);
bool Q3_UseHoldable(edict_t *ent);
bool Q3_PickupHealth(edict_t *ent, edict_t *other);
int  Q3_HealthSound(const edict_t *ent);
void Q3_DroppedItem(edict_t *dropped);
gitem_t *Q3_DemoItem(edict_t *ent, const char *classname);
bool Q3_PowerupPickupSound(edict_t *ent, edict_t *other);
int  Q3_QuadUseSound(void);
int  Q3_QuadFireSound(void);
void Q3_ItemRespawned(edict_t *ent);
bool Q3_PickupArmor(edict_t *ent, edict_t *other);
void Q3_GiveSpawnKit(gclient_t *client);
short Q3_PmoveGravity(edict_t *ent, short gravity);
bool Q3_HasteExtraThink(edict_t *ent);
int  Q3_BattleSuitDamage(edict_t *targ, int damage, int dflags, int mod);
bool Q3_BattleSuitActive(gclient_t *client);
int  Q3_FallingDamage(float delta);
void Q3_Knockback(edict_t *targ, const vec3_t dir, int knockback);
bool Q3_GibStyle(const edict_t *victim);
bool Q3_GibDeath(int health);
void Q3_GibEntity(edict_t *self);

//
// g_q3weap.c - Quake III's weapons in the bot match (level.q3_weapons)
//
bool Q3W_ClientQ3(const gclient_t *client);
bool Q3W_PlayerQ3(const edict_t *ent);
gitem_t *Q3W_Counterpart(const gitem_t *item);
gitem_t *Q3W_FindItem(edict_t *ent, const char *name);
gitem_t *Q3W_ItemFor(const edict_t *item_ent, const edict_t *player);
const char *Q3W_SpawnClassname(edict_t *ent, const char *classname);
const char *Q3W_MapClassname(edict_t *ent, const char *classname, const char *q2_name);
gitem_t *Q3W_DemoGun(int weapon, int *flash, const char **shot, const char **ready, const char **firing);
void Q3W_ItemModel(edict_t *ent);
void Q3W_DroppedItem(edict_t *dropped);
bool Pickup_Q3Weapon(edict_t *ent, edict_t *other);
bool Q3W_PickupAmmo(edict_t *ent, edict_t *other);
void Q3W_GiveSpawnKit(gclient_t *client);
void Q3W_Precache(void);
int  Q3W_Guns(void);    // Q3W_NUM, or Q3W_FIRST_TA without Team Arena's data
void Q3W_WeaponChanged(edict_t *ent);
void Weapon_Q3(edict_t *ent);
void Q3W_Think(edict_t *ent, const usercmd_t *ucmd);
bool Q3W_KeepsOnDeath(const gitem_t *item);
const char *Q3W_Obituary(int mod, bool self_kill, const char **message2, edict_t *self);

//
// g_q1weap.c - Quake's weapons in the bot match (level.q1_weapons)
//
bool Q1W_Available(void);
bool Q1W_ClientQ1(const gclient_t *client);
bool Q1W_PlayerQ1(const edict_t *ent);
gitem_t *Q1W_ItemFor(const edict_t *item_ent, const edict_t *player);
gitem_t *Q1W_FindItem(edict_t *ent, const char *name);
const char *Q1W_SpawnClassname(const char *classname);
void Q1W_ItemModel(edict_t *ent);
bool Q1W_RaiseOnPickup(edict_t *player, const gitem_t *item);
bool Q1W_NoAmmoChange(edict_t *ent);
bool Pickup_Q1Weapon(edict_t *ent, edict_t *other);
bool Q1W_PickupAmmo(edict_t *ent, edict_t *other);
void Q1W_GiveSpawnKit(gclient_t *client);
void Q1W_Precache(void);
void Q1W_WeaponChanged(edict_t *ent);
void Weapon_Q1(edict_t *ent);
bool Weapon_IsQuadfire(void);   // p_weapon.c: this think runs twice (dualfire, haste)
bool Q1W_KeepsOnDeath(const gitem_t *item);
const char *Q1W_AmmoIcon(const gitem_t *weapon);
const char *Q1W_Obituary(int mod, bool self_kill, const char **message2, edict_t *self);
bool IsFemale(edict_t *ent);
bool IsNeutral(edict_t *ent);
void Q3_ClientFrame(edict_t *ent);
void Q3_ClientEffects(edict_t *ent);
void Q3_ClientSound(edict_t *ent);
bool Q3_PowerupTimerStat(edict_t *ent);
void Q3_ClearPowerups(gclient_t *client);
bool Q3_DropsPowerups(void);
void Q3_TossPowerups(edict_t *self);
int Powerup_Timeout(int normal);    // g_items.c: a dropped powerup's carried frames, else normal

// defined elsewhere, used by g_q3.c
void InitTrigger(edict_t *self);
void droptofloor(edict_t *ent);
edict_t *SelectRandomDeathmatchSpawnPoint(void);

//
// g_ctf.c - capture the flag, `ctf 1` in deathmatch
//
extern  cvar_t  *ctf;

// the CTF HUD, in the stats nothing else uses (shared.h: 24..31 are free)
#define STAT_CTF_TEAM1_PIC          24
#define STAT_CTF_TEAM1_CAPS         25
#define STAT_CTF_TEAM2_PIC          26
#define STAT_CTF_TEAM2_CAPS         27
#define STAT_CTF_FLAG_PIC           28
#define STAT_CTF_JOINED_TEAM1_PIC   29
#define STAT_CTF_JOINED_TEAM2_PIC   30
#define STAT_CTF_TECH               31
// Team Arena's Harvester: the skulls carried, next to STAT_CTF_FLAG_PIC's
// skull. STAT_FLASHLIGHT's slot: its maps have no trigger_flashlight, and a
// count never reaches STAT_FLASHLIGHT_ON.
#define STAT_TA_SKULLS              18
// Team Arena's persistent powerup outside CTF (TA_SetStats): STAT_CTF_FLAG_PIC's
// slot, which nothing else writes then - not STAT_CTF_TECH's, which is
// STAT_Q3_FRAGLIMIT in a free-for-all (G_SetQ3ScoreStats). In CTF's games it
// stays where the tech goes (CTF_SetStats).
#define STAT_TA_PERSISTENT          28

#define CTF_GRAPPLE_STATE_FLY       0
#define CTF_GRAPPLE_STATE_PULL      1
#define CTF_GRAPPLE_STATE_HANG      2

bool G_CTF(void);
void CTF_Init(void);
const char *CTF_MixNextMap(void);   // bot_ctf_mix: the next CTF map, of every game's, or NULL
void CTF_Precache(void);
const char *CTF_StatusBar(const char *dm_statusbar);
void CTF_LevelStart(void);
bool CTF_CheckRules(void);
int  CTF_Caps(int team);
bool CTF_HasFlag(const edict_t *ent);
bool CTF_HasTech(const edict_t *ent);
edict_t *CTF_BaseFlag(int team);
edict_t *CTF_DroppedFlag(int team);
edict_t *CTF_Carrier(int team);
edict_t *CTF_SpawnPoint(edict_t *ent);
void CTF_FlagSetup(edict_t *ent);
bool CTFPickup_Flag(edict_t *ent, edict_t *other);
void CTFDrop_Flag(edict_t *ent, gitem_t *item);
bool CTFPickup_Tech(edict_t *ent, edict_t *other);
void CTFDrop_Tech(edict_t *ent, gitem_t *item);
void CTFWeapon_Grapple(edict_t *ent);
void CTF_GivePersistant(gclient_t *client);
void CTF_PlayerResetGrapple(edict_t *ent);
bool CTF_FireQ3Grapple(edict_t *ent, vec3_t start, vec3_t dir);    // Quake III's hook
void CTF_ResetGrapple(edict_t *hook);
void CTF_ClientThink(edict_t *ent);
void CTF_ClientFrame(edict_t *ent);
void CTF_PlayerDied(edict_t *self, edict_t *attacker);
void CTF_PlayerLeft(edict_t *ent);
void CTF_ClientEffects(edict_t *player);
void CTF_SetStats(edict_t *ent);
void CTF_CheckHurtCarrier(edict_t *targ, edict_t *attacker);
int  CTF_ApplyResistance(edict_t *ent, int dmg);
int  CTF_ApplyStrength(edict_t *ent, int dmg);
bool CTF_HasHaste(edict_t *ent);
void SP_info_player_team1(edict_t *self);
void SP_info_player_team2(edict_t *self);
void CTF_AddTeamScore(int team, int points);    // Team Arena's scores (g_ta.c)
void CTF_CaptureSound(edict_t *ent, int team, bool score_line);    // ... and their sound
bool CTF_FlagInGame(const gitem_t *item);
void CTF_DropCarriedFlag(edict_t *ent);         // the personal teleporter's drop

//
// g_ta.c - Quake III Team Arena
//
// CTF's game on a Team Arena map, `ctf` (level.ta_mode)
#define TA_MODE_CTF         1
#define TA_MODE_ONEFLAG     2
#define TA_MODE_OVERLOAD    3
#define TA_MODE_HARVESTER   4

// the persistent powerups (TA_Persistent)
enum {
    TA_NONE,
    TA_SCOUT,
    TA_GUARD,
    TA_DOUBLER,
    TA_AMMOREGEN,
    TA_PERSISTENT_NUM
};

void TA_Init(void);
void TA_LevelStart(void);
void TA_Precache(void);
int  TA_GameMode(void);
const char *TA_GametypeName(void);
bool TA_SpawnFiltered(void);
bool TA_SpawnEntity(edict_t *ent);
bool TA_PickupPersistent(edict_t *ent, edict_t *other);
bool TA_PickupSkull(edict_t *ent, edict_t *other);
void Use_TAKamikaze(edict_t *ent, gitem_t *item);
void Use_TAInvulnerability(edict_t *ent, gitem_t *item);
int  TA_Persistent(const edict_t *ent);
#define TA_HasPersistent(ent, kind) (TA_Persistent(ent) == (kind))
bool TA_CanPickup(edict_t *ent, edict_t *other);
int  TA_HealthCap(const edict_t *other);
int  TA_ArmorCap(const edict_t *other);
int  TA_DamageScale(const edict_t *attacker);
float TA_FireScale(const edict_t *ent);
bool TA_Invulnerable(const edict_t *ent);
bool TA_BlockDamage(edict_t *targ, edict_t *attacker, int dflags, int mod);
void TA_PlayerDied(edict_t *self);
void TA_BodyGibbed(edict_t *self);
void TA_PlayerLeft(edict_t *ent);
void TA_TeleporterDrops(edict_t *ent);
void TA_ClientFrame(edict_t *ent);
void TA_SetStats(edict_t *ent);
bool TA_SkirmishActive(void);
bool TA_SkirmishBot(int i, const char **skin, int *team, const char **name);
float TA_SkirmishCaptureLimit(void);
bool TA_SkirmishExit(void);
edict_t *TA_Obelisk(int team);
bool TA_EnemyObelisk(const edict_t *self, const edict_t *ent);
int TA_SkullTeam(const edict_t *ent);
const char *TA_StatusBar(const char *dm_statusbar);
// Quake III's sounds (sound/teamplay, ...) to one player / a team's (g_ctf.c's too)
void TA_LocalSound(edict_t *ent, const char *sound);
void TA_TeamSound(int team, const char *sound);
// Team Arena's HUD and voice chats (client hud_q3.c)
void TA_AddLocation(edict_t *ent);
void TA_RunFrame(void);
void TA_FlagTaken(edict_t *player, int team);
bool TA_VoiceCommand(edict_t *ent, const char *cmd);

//
// g_sp.c - the Quake III Arena campaign
//
extern  cvar_t  *sp_campaign;
extern  cvar_t  *sp_skill;

void SP_Init(void);
void SP_LevelRules(void);
bool SP_Active(void);
int  SP_Skill(void);
float G_FragLimit(void);
float G_TimeLimit(void);
int  SP_NumBots(void);
const char *SP_BotSkin(int i);
float SP_BotDelay(int i);
int  SP_BotSkillLevel(void);

// g_botchar.c: a Quake III bot's character (botfiles/bots/<name>_c.c)
enum {
    BCH_ATTACK_SKILL,
    BCH_AIM_SKILL,
    BCH_AIM_ACCURACY,
    BCH_VIEW_FACTOR,
    BCH_VIEW_MAXCHANGE,
    BCH_REACTIONTIME,
    BCH_FIRETHROTTLE,
    BCH_ALERTNESS,
    BCH_WALKER,
    BCH_JUMPER,
    BCH_CROUCHER,
    BCH_AIM_ACCURACY_MACHINEGUN,
    BCH_AIM_ACCURACY_SHOTGUN,
    BCH_AIM_ACCURACY_ROCKETLAUNCHER,
    BCH_AIM_ACCURACY_GRENADELAUNCHER,
    BCH_AIM_ACCURACY_LIGHTNING,
    BCH_AIM_ACCURACY_PLASMAGUN,
    BCH_AIM_ACCURACY_RAILGUN,
    BCH_AIM_ACCURACY_BFG10K,
    BCH_AIM_SKILL_ROCKETLAUNCHER,
    BCH_AIM_SKILL_GRENADELAUNCHER,
    BCH_AIM_SKILL_PLASMAGUN,
    BCH_AIM_SKILL_BFG10K,
    BCH_NUM
};

typedef struct {
    bool    loaded;
    float   skill;              // Quake III's, 1..5
    char    name[32];
    float   c[BCH_NUM];
} bot_character_t;

bool  BotChar_Load(const char *name, float skill, bot_character_t *out);
void  BotChar_EngineFile(const char *name, char *out, size_t size);
float BotChar_BFloat(const bot_character_t *ch, int index, float lo, float hi);
int  SP_BotHandicap(void);
void SP_BotJoined(const char *skin);
void SP_SpawnHealth(edict_t *ent);
int  SP_ScaleDamage(edict_t *targ, edict_t *attacker, int damage);
bool SP_AccuracyTarget(const edict_t *attacker, const edict_t *target);
void SP_AccuracyShot(edict_t *ent);
void SP_AccuracyHit(edict_t *ent);
void SP_RailHits(edict_t *ent, int hits);
void SP_PlayerKilled(edict_t *self, edict_t *inflictor, edict_t *attacker);
void SP_FragMessage(edict_t *attacker, edict_t *self);
void SP_RunFrame(void);
void SP_BeginIntermission(void);
void SP_PodiumThink(void);
void SP_Intermission(void);

void Bot_WrapImports(void);
void Bot_Init(void);
void Bot_GameRead(void);
void Bot_LevelStart(void);
void Bot_RunFrame(void);
bool Bot_IsBot(const edict_t *ent);
int  Bot_TeamTask(const edict_t *self);     // Quake III's teamTask: 0 none, 1 offense, 2 defense
void Bot_Damaged(edict_t *self, edict_t *attacker);
void Bot_ClientConnecting(edict_t *ent);
bool Bot_ServerCommand(const char *cmd);
// co-op with bots (g_bot.c CO-OP)
bool G_BotCoop(void);
bool Bot_CoopSpawnSpot(edict_t *ent, vec3_t origin, vec3_t angles);
bool Bot_CoopBlocksExit(const edict_t *ent, const edict_t *trigger);

//
// g_q3bot.c - Quake III's own bot engine (q3bot/), bot_q3_ai 2
//
void BotEngine_SaveEntities(const char *entities);
bool BotEngine_Load(void);
bool BotEngine_Ready(void);
void BotEngine_Shutdown(void);
bool BotEngine_Add(edict_t *ent, const char *charfile, float skill, const char *name);
void BotEngine_Remove(edict_t *ent);
bool BotEngine_Running(const edict_t *ent);
void BotEngine_Frame(void);
void BotEngine_Chat(edict_t *to, const char *msg);
void BotEngine_Damaged(edict_t *targ, edict_t *attacker);
int  BotEngine_MeansOfDeath(int mod);
void BotEngine_Obituary(edict_t *self, edict_t *attacker, int mod);
void BotEngine_PowerupRespawned(void);
void BotEngine_Print(edict_t *to, int printlevel, const char *msg);
void BotEngine_FlagTaken(int flagteam);
void BotEngine_FlagReturned(int flagteam);
void BotEngine_FlagCaptured(int team);

//
// g_svcmds.c
//
void ServerCommand(void);
bool SV_FilterPacket(char *from);

//
// p_view.c
//
void ClientEndServerFrame(edict_t *ent);

//
// p_hud.c
//
void MoveClientToIntermission(edict_t *client);
void G_SetStats(edict_t *ent);
void G_SetSpectatorStats(edict_t *ent);
void G_CheckChaseStats(edict_t *ent);
void G_SendInventory(edict_t *ent);
void G_ResetInventoryTracking(edict_t *ent);
void ValidateSelectedItem(edict_t *ent);
void DeathmatchScoreboardMessage(edict_t *client, edict_t *killer);
bool G_RereleaseHud(edict_t *ent);
void G_Rumble(edict_t *ent, float low, float high, int msec);
void G_UpdateLevelEntry(void);
void G_SetLevelEntry(void);
void G_EndOfUnitMessage(bool press_button);

//
// g_pweapon.c
//
void PlayerNoise(edict_t *who, vec3_t where, int type);

//
// m_move.c
//
bool M_CheckBottom(edict_t *ent);
bool M_walkmove(edict_t *ent, float yaw, float dist);
void M_MoveToGoal(edict_t *ent, float dist);
void M_ChangeYaw(edict_t *ent);

//
// g_phys.c
//
void G_RunEntity(edict_t *ent);

//
// g_main.c
//
void SaveClientData(void);
void FetchClientEntData(edict_t *ent);

//
// g_chase.c
//
void UpdateChaseCam(edict_t *ent);
void ChaseNext(edict_t *ent);
void ChasePrev(edict_t *ent);
void GetChaseTarget(edict_t *ent);

//============================================================================

// client_t->anim_priority
#define ANIM_BASIC      0       // stand / run
#define ANIM_WAVE       1
#define ANIM_JUMP       2
#define ANIM_PAIN       3
#define ANIM_ATTACK     4
#define ANIM_DEATH      5
#define ANIM_REVERSE    6


// client data that stays across multiple level loads
typedef struct {
    char        userinfo[MAX_INFO_STRING];
    char        netname[16];
    int         hand;

    bool        connected;  // a loadgame will leave valid entities that
                            // just don't have a connection yet

    // values saved and restored from edicts when changing levels
    int         health;
    int         max_health;
    int         savedFlags;

    int         selected_item;
    int         inventory[MAX_ITEMS];

    // ammo capacities
    int         max_bullets;
    int         max_shells;
    int         max_rockets;
    int         max_grenades;
    int         max_cells;
    int         max_slugs;
    int         max_magslug;
    int         max_tesla;
    int         max_disruptor;
    int         max_trap;
    int         max_flechettes;
    int         max_prox;
    int         max_q3_lightning;   // Quake III's Lightning Gun and BFG ammo
    int         max_q3_bfg;
    int         max_q3_nails;       // Team Arena's
    int         max_q3_mines;
    int         max_q3_belt;

    gitem_t     *weapon;
    gitem_t     *lastweapon;

    int         power_cubes;    // used for tracking the cubes in coop games
    int         score;          // for calculating total unit score in coop games

    int         game_helpchanged;
    int         helpchanged;
    int         game_help1changed;  // rerelease objective announcements
    int         game_help2changed;

    bool        spectator;      // client is a spectator
} client_persistant_t;

// client data that stays across deathmatch respawns
typedef struct {
    client_persistant_t coop_respawn;   // what to set client->pers to on a respawn
    int         enterframe;         // level.framenum the client entered the game
    int         score;              // frags, etc
    vec3_t      cmd_angles;         // angles sent over in the last command

    bool        spectator;          // client is a spectator

    // teamplay: TEAM_RED / TEAM_BLUE. Kept by InitClientResp, so a team holds
    // across respawns and level changes; cleared on a fresh connection.
    int         team;

    // CTF (g_ctf.c): level.time of each, for its bonuses
    float       ctf_lasthurtcarrier;
    float       ctf_lastreturnedflag;
    float       ctf_lastfraggedcarrier;
    float       ctf_flagsince;

    bool        q3_spawned;         // spawned once on this Quake III map

    // the Quake III campaign's counts for this arena (g_sp.c)
    int         sp_shots, sp_hits;  // accuracy
    int         sp_accurate;        // railgun hits in a row, toward "impressive"
    int         sp_impressive, sp_excellent, sp_gauntlet;
    int         sp_deaths;
    float       sp_last_kill;       // level.time, for "excellent"
} client_respawn_t;

// this structure is cleared on each PutClientInServer(),
// except for 'client->pers'
struct gclient_s {
    // known to server
    player_state_t  ps;             // communicated by server to clients
    int             ping;

    // private to game
    client_persistant_t pers;
    client_respawn_t    resp;
    pmove_state_t       old_pmove;  // for detecting out-of-pmove changes

    bool        showscores;         // set layout stat
    bool        showinventory;      // set layout stat
    bool        showhelp;
    bool        showeou;            // [rerelease] the end of unit screen is up
    bool        showhelpicon;

    int         ammo_index;

    int         buttons;
    int         oldbuttons;
    int         latched_buttons;

    bool        weapon_thunk;

    gitem_t     *newweapon;

    // sum up damage over an entire frame, so
    // shotgun blasts give a single big kick
    int         damage_armor;       // damage absorbed by armor
    int         damage_parmor;      // damage absorbed by power armor
    int         damage_blood;       // damage taken out of health
    int         damage_knockback;   // impact damage
    vec3_t      damage_from;        // origin for vector calculation

    // [rerelease] cl_rerelease_hud: where this frame's damage came from, for
    // the directional indicators, and how much this player dealt, for the
    // hit marker. Both are sent and cleared in ClientEndServerFrame.
    struct {
        vec3_t  from;
        int     health, armor, power;
    } damage_indicators[MAX_DAMAGE_INDICATORS];
    int         num_damage_indicators;
    int         hit_marker_damage;


    float       killer_yaw;         // when dead, look at killer

    weaponstate_t   weaponstate;
    vec3_t      kick_angles;    // weapon kicks
    vec3_t      kick_origin;
    float       v_dmg_roll, v_dmg_pitch, v_dmg_time;    // damage kicks
    float       fall_time, fall_value;      // for view drop on fall
    float       damage_alpha;
    float       bonus_alpha;
    vec3_t      damage_blend;
    vec3_t      v_angle;            // aiming direction
    float       bobtime;            // so off-ground doesn't change it
    vec3_t      oldviewangles;
    vec3_t      oldvelocity;

    int         next_drown_framenum;
    int         old_waterlevel;
    int         breather_sound;

    int         machinegun_shots;   // for weapon raising

    // animation vars
    int         anim_end;
    int         anim_priority;
    bool        anim_duck;
    bool        anim_run;

    // powerup timers
    int         quad_framenum;
    int         double_framenum;    // Double Damage (item_double, rogue)
    int         quadfire_framenum;  // DualFire Damage (item_quadfire, xatrix)
    int         tracker_pain_framenum;  // being chewed on by a disruptor
    int         quake_framenum;         // target_earthquake view shake
    int         invincible_framenum;
    int         breather_framenum;
    int         enviro_framenum;
    // ROGUE powerups. Framenums, 0 = inactive, same convention as the rest.
    int         ir_framenum;            // IR goggles: RDF_IRGOGGLES + a red tint
    int         invisible_framenum;     // Cloak: translucent, and monsters lose you

    // Quake III Arena powerups and map state (g_q3.c)
    int         q3_haste_framenum;
    int         q3_regen_framenum;
    int         q3_flight_framenum;
    int         q3_battlesuit_framenum;
    int         q3_tick_framenum;       // next once-a-second Regen / run-down
    int         q3_suit_sound_framenum;
    float       q3_haste_accum;         // Haste's extra weapon thinks
    edict_t     *q3_jumppad;            // the pad touched last, and when:
    int         q3_jumppad_framenum;    // it thumps once per jump
    float       q3_pad_gravity;         // a too-fast pad's flight: its gravity scale, 0 none (g_q3.c)

    // Team Arena (g_ta.c): the persistent powerup held - the item on the map,
    // hidden while it is carried and back on its spot at the holder's death -
    // the skulls carried in Harvester, the invulnerability sphere's end, the
    // prox mine stuck on this player, and Ammo Regen's ms per ammo kind
    edict_t     *ta_persistent;
    int         ta_skulls;
    int         ta_invul_framenum;
    edict_t     *ta_stuck_mine;
    edict_t     *ta_invul_sphere;   // its invulnerability sphere, drawn round it (g_ta.c)
    int         ta_ammo_ms[16];
    int         ta_tick_ms;             // the Guard's regeneration, once a second

    // Quake III's weapons (g_q3weap.c): bg_pmove.c's weaponTime, run per
    // usercmd in milliseconds, and the shots fired, which the view weapon's
    // flash and recoil key on (ps.gunframe)
    int         q3_weapon_time;
    int         q3_shots;
    int         q3_lightning_framenum;  // the beam's one message a frame went out
    // ms of this client's commands run since the last server frame: where in
    // the 100 ms a missile was fired (Q3W_Missile, edict_t q3_late_ms)
    int         q3_cmd_msec;

    // Quake's weapons (g_q1weap.c), run on the weapon's 10 Hz think as
    // player.qc's frames were: weapons.qc's attack_finished in thinks, the
    // view weapon's last frame of the running animation (0 none), the axe's
    // hit frame, and when the Thunderbolt's hit sound comes round again
    int         q1_attack_ticks;
    int         q1_anim_end;
    int         q1_axe_frame;
    int         q1_lightning_sound_framenum;

    bool        grenade_blew_up;
    int         grenade_framenum;
    int         silencer_shots;
    int         weapon_sound;

    int         pickup_msg_framenum;

    float       flood_locktill;     // locked from talking
    float       flood_when[10];     // when messages were said
    int         flood_whenhead;     // head pointer for when said

    int         respawn_framenum;   // can respawn when time > this

    edict_t     *chase_target;      // player we are chasing
    bool        update_chase;       // need to update chase info?

    // ROGUE - the one power sphere this player currently has out. Only one is
    // allowed at a time, so the item use functions check this before spawning
    // another, and the sphere clears it when it explodes.
    edict_t     *owned_sphere;

    // [rerelease] the last monster that found this player (FoundTarget), for
    // AI_GetMonsterAlertedByPlayers: other monsters that can see it wake up
    edict_t     *sight_entity;
    int         sight_entity_framenum;

    // [rerelease] the "Quake II 64 does not have crouching." hint: how many
    // crouch presses have been counted and when it may next be shown. Not
    // saved and cleared on every spawn, so a level starts the count afresh.
    int         n64_crouch_warn_times;
    int         n64_crouch_warn_framenum;

    // CTF (g_ctf.c): the grappling hook out, and the techs' timers
    edict_t     *ctf_grapple;
    int         ctf_grapplestate;   // CTF_GRAPPLE_STATE_*
    float       ctf_grapplereleasetime;
    float       ctf_regentime;
    float       ctf_techsndtime;
    float       ctf_lasttechmsg;
};


struct edict_s {
    entity_state_t  s;
    struct gclient_s    *client;    // NULL if not a player
                                    // the server expects the first part
                                    // of gclient_s to be a player_state_t
                                    // but the rest of it is opaque

    qboolean    inuse;
    int         linkcount;

    // FIXME: move these fields to a server private sv_entity_t
    list_t      area;               // linked to a division node or leaf

    int         num_clusters;       // if -1, use headnode instead
    int         clusternums[MAX_ENT_CLUSTERS];
    int         headnode;           // unused if num_clusters != -1
    int         areanum, areanum2;

    //================================

    int         svflags;
    vec3_t      mins, maxs;
    vec3_t      absmin, absmax, size;
    solid_t     solid;
    int         clipmask;
    edict_t     *owner;


    // DO NOT MODIFY ANYTHING ABOVE THIS, THE SERVER
    // EXPECTS THE FIELDS IN THAT ORDER!

    //================================
    int         movetype;
    int         flags;

    char        *model;
    float       freetime;           // sv.time when the object was freed

    //
    // only used locally in game, not by server
    //
    char        *message;
    char        *classname;
    int         spawnflags;

    int         timestamp;

    float       angle;          // set in qe3, -1 = up, -2 = down
    char        *target;
    char        *targetname;
    char        *killtarget;
    char        *team;
    char        *pathtarget;
    char        *deathtarget;
    // [rerelease] fired every time this monster is hurt, and once more when it
    // dies. 18 bosses in the shipped maps carry it.
    char        *healthtarget;
    // [rerelease] handed to the item this monster drops on death (the "item"
    // key), so picking that item up fires it. NOT the name of the item to drop
    // - see monster_death_use().
    char        *itemtarget;
    char        *combattarget;
    edict_t     *target_ent;

    float       speed, accel, decel;
    vec3_t      movedir;
    vec3_t      pos1, pos2;
    int         plat2flags;     // func_plat2 state bits (Ground Zero)
    float       last_move_time; // func_plat2 re-trigger debounce

    vec3_t      velocity;
    vec3_t      avelocity;
    int         mass;
    int         air_finished_framenum;
    float       gravity;        // per entity gravity multiplier (1.0 is normal)
                                // use for lowgrav artifact, flares

    edict_t     *goalentity;
    edict_t     *movetarget;
    float       yaw_speed;
    float       ideal_yaw;

    int         nextthink;
    void        (*prethink)(edict_t *ent);
    void        (*think)(edict_t *self);
    void        (*blocked)(edict_t *self, edict_t *other);         // move to moveinfo?
    void        (*touch)(edict_t *self, edict_t *other, cplane_t *plane, csurface_t *surf);
    void        (*use)(edict_t *self, edict_t *other, edict_t *activator);
    void        (*pain)(edict_t *self, edict_t *other, float kick, int damage);
    void        (*die)(edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point);

    int         touch_debounce_framenum;        // are all these legit?  do we need more/less of them?
    int         pain_debounce_framenum;
    int         damage_debounce_framenum;
    int         fly_sound_debounce_framenum;    // move to clientinfo
    int         last_move_framenum;

    int         health;
    int         max_health;
    int         gib_health;
    int         deadflag;
    int         show_hostile;

    int         powerarmor_framenum;

    char        *map;           // target_changelevel

    int         viewheight;     // height above origin where eyesight is determined
    int         takedamage;
    int         dmg;
    int         radius_dmg;
    float       dmg_radius;
    int         sounds;         // make this a spawntemp var?
    int         count;

    edict_t     *chain;
    edict_t     *enemy;
    edict_t     *oldenemy;
    edict_t     *activator;
    edict_t     *groundentity;
    int         groundentity_linkcount;
    int         old_origin_framenum;    // G_RunFrame took s.old_origin at frame start
    edict_t     *teamchain;
    edict_t     *teammaster;

    // rerelease: the parasite's proboscis barb, while one is out. Lives on the
    // parasite; the barb itself points back with ->owner.
    edict_t     *proboscus;

    // rerelease: the shambler's lightning beam entity, while one is up.
    // NOTE the client discards the MODEL on any RF_BEAM entity
    // (src/client/entities.c sets ent.model = 0), so this draws as a plain
    // coloured beam rather than the lightning model - the same limitation the
    // parasite's proboscis hit.
    edict_t     *beam;
    // the second dabeam (the brain's left eye, the guardian's other emitter)
    edict_t     *beam2;

    edict_t     *mynoise;       // can go in client only
    edict_t     *mynoise2;

    int         noise_index;
    int         noise_index2;
    float       volume;
    float       attenuation;

    // timing variables
    float       wait;
    float       delay;          // before firing targets
    float       random;

    int         last_sound_framenum;

    int         watertype;
    int         waterlevel;

    vec3_t      move_origin;
    vec3_t      move_angles;

    // move this to clientinfo?
    int         light_level;

    int         style;          // also used as areaportal number

    // [rerelease] target_camera / path_corner behaviour flags. id calls these
    // "hackflags"; they come straight off the map and only the N64 maps set them.
    int         hackflags;

    // [rerelease] trigger_relay: only fire when these cross-level trigger bits are set
    int         crosslevel_flags;

    // rerelease brush-model animation (func_animation, and 52 animated
    // func_buttons across 21 of the shipped maps)
    bmodel_anim_t bmodel_anim;

    gitem_t     *item;          // for bonus items
    // a weapon pickup in a bot match whose guns go by player model
    // (g_q3_weapons 2): what a player of the OTHER game takes from it - the
    // Quake III gun for a Quake II player on a Quake II map and the reverse
    gitem_t     *q3_alt_item;

    // common data blocks
    moveinfo_t      moveinfo;
    monsterinfo_t   monsterinfo;

	qboolean monsterFireHyperBlaster;
	int death_count;

    // ROGUE - the surface a wall/ceiling turret is mounted on, recorded from
    // its spawn angles before it starts tracking a target.
    vec3_t      offset;

    // ROGUE - which way is down for this entity. Vanilla Quake II has a single
    // global gravity direction; the stalker walks on ceilings, so it needs its
    // own. Defaulted to (0,0,-1) in G_InitEdict, and every consumer only takes
    // the inverted path when gravityVector[2] > 0 - so an entity that never
    // touches it behaves exactly as it did before.
    vec3_t      gravityVector;

    // ROGUE hint paths.  hint_chain is the permanent map-order link built once
    // by InitHintPaths; the other two are scratch lists that
    // monsterlost_checkhint rebuilds on every call, one filtered by what the
    // MONSTER can see and one by what its ENEMY can see.  hint_chain_id says
    // which of the map's chains this node belongs to.
    edict_t     *hint_chain;
    edict_t     *monster_hint_chain;
    edict_t     *target_hint_chain;
    int         hint_chain_id;

    // [rerelease] frame this entity died on; FL_ALIVE_KNOCKBACK_ONLY lets that
    // frame's hits still knock the body about
    int         dead_framenum;

    // a Quake III missile fired this many ms into the server's frame: its
    // first move (SV_Physics_Toss) takes only the rest of the frame
    int         q3_late_ms;
    // a Quake III missile no frame has carried yet: set when fired, cleared
    // after its first move (SV_Physics_Toss); a plasma ball that goes off
    // before then is TE_Q3_PLASMA_UNSEEN. pos1 holds its muzzle.
    bool        q3_unseen;

    // Team Arena (g_ta.c): the team a thing belongs to - a persistent
    // powerup's own team (its map spawnflags 2 red / 4 blue as TEAM_*), an
    // obelisk's, a skull's colour, a prox mine's owner's
    int         ta_team;
    // ... and the kamikaze's blast and shockwave hit each thing once in three
    // seconds (g_weapon.c kamikazeTime / kamikazeShockTime)
    int         ta_kami_framenum;
    int         ta_kami_shock_framenum;
};

