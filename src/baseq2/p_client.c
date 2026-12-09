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
#include "g_local.h"
#include "m_player.h"

void ClientUserinfoChanged(edict_t *ent, char *userinfo);

void SP_misc_teleporter_dest(edict_t *ent);

//
// Gross, ugly, disgustuing hack section
//

// this function is an ugly as hell hack to fix some map flaws
//
// the coop spawn spots on some maps are SNAFU.  There are coop spots
// with the wrong targetname as well as spots with no name at all
//
// we use carnal knowledge of the maps to fix the coop spot targetnames to match
// that of the nearest named single player spot

void SP_FixCoopSpots(edict_t *self)
{
    edict_t *spot;
    vec3_t  d;

    spot = NULL;

    while (1) {
        spot = G_Find(spot, FOFS(classname), "info_player_start");
        if (!spot)
            return;
        if (!spot->targetname)
            continue;
        VectorSubtract(self->s.origin, spot->s.origin, d);
        if (VectorLength(d) < 384) {
            if ((!self->targetname) || Q_stricmp(self->targetname, spot->targetname) != 0) {
//              gi.dprintf("FixCoopSpots changed %s at %s targetname from %s to %s\n", self->classname, vtos(self->s.origin), self->targetname, spot->targetname);
                self->targetname = spot->targetname;
            }
            return;
        }
    }
}

// now if that one wasn't ugly enough for you then try this one on for size
// some maps don't have any coop spots at all, so we need to create them
// where they should have been

void SP_CreateCoopSpots(edict_t *self)
{
    edict_t *spot;

    if (Q_stricmp(level.mapname, "security") == 0) {
        spot = G_Spawn();
        spot->classname = "info_player_coop";
        spot->s.origin[0] = 188 - 64;
        spot->s.origin[1] = -164;
        spot->s.origin[2] = 80;
        spot->targetname = "jail3";
        spot->s.angles[1] = 90;

        spot = G_Spawn();
        spot->classname = "info_player_coop";
        spot->s.origin[0] = 188 + 64;
        spot->s.origin[1] = -164;
        spot->s.origin[2] = 80;
        spot->targetname = "jail3";
        spot->s.angles[1] = 90;

        spot = G_Spawn();
        spot->classname = "info_player_coop";
        spot->s.origin[0] = 188 + 128;
        spot->s.origin[1] = -164;
        spot->s.origin[2] = 80;
        spot->targetname = "jail3";
        spot->s.angles[1] = 90;

        return;
    }
}


/*
=================
SpawnPoint_FixStuck

[rerelease] a spawn point whose player-sized box starts in solid is nudged
out with G_FixStuckObject, so the player isn't spawned stuck in a wall.
The spot is not linked, so the player box is only put on it for the test.
=================
*/
static void SpawnPoint_FixStuck(edict_t *self)
{
    static const vec3_t player_mins = { -16, -16, -24 };
    static const vec3_t player_maxs = { 16, 16, 32 };
    vec3_t  fixed;

    if (!gi.trace(self->s.origin, player_mins, player_maxs, self->s.origin, self, MASK_SOLID).startsolid)
        return;

    VectorCopy(player_mins, self->mins);
    VectorCopy(player_maxs, self->maxs);
    VectorCopy(self->s.origin, fixed);
    if (G_FixStuckObject(self, fixed, MASK_SOLID) == STUCK_FIXED)
        VectorCopy(fixed, self->s.origin);
    VectorClear(self->mins);
    VectorClear(self->maxs);
}

/*
[Paril-KEX] on the N64 maps a spawn point can sit on an elevator; letting it
fall as a player-sized toss trigger lets it ride the lift, so a respawn
lands where the lift is now, not in the air where it started.
*/
void info_player_start_drop(edict_t *self)
{
    self->solid = SOLID_TRIGGER;
    self->movetype = MOVETYPE_TOSS;
    VectorSet(self->mins, -16, -16, -24);
    VectorSet(self->maxs, 16, 16, 32);
    gi.linkentity(self);
}

static void SpawnPoint_Setup(edict_t *self)
{
    SpawnPoint_FixStuck(self);

    if (level.is_n64) {
        self->think = info_player_start_drop;
        self->nextthink = level.framenum + 1;
    }
}

/*QUAKED info_player_start (1 0 0) (-16 -16 -24) (16 16 32)
The normal starting point for a level.
*/
void SP_info_player_start(edict_t *self)
{
    SpawnPoint_Setup(self);

    if (!coop->value)
        return;
    if (Q_stricmp(level.mapname, "security") == 0) {
        // invoke one of our gross, ugly, disgusting hacks
        self->think = SP_CreateCoopSpots;
        self->nextthink = level.framenum + 1;
    }
}

/*QUAKED info_player_deathmatch (1 0 1) (-16 -16 -24) (16 16 32)
potential spawning position for deathmatch games
*/
void SP_info_player_deathmatch(edict_t *self)
{
    if (!deathmatch->value) {
        G_FreeEdict(self);
        return;
    }
    SP_misc_teleporter_dest(self);
}

/*QUAKED info_player_coop (1 0 1) (-16 -16 -24) (16 16 32)
potential spawning position for coop games
*/

/*QUAKED info_player_coop_lava (1 0 1) (-16 -16 -24) (16 16 32)
ROGUE - a coop spawn point placed on the safe side of the lava in rmine2.
26 instances, all in that one map. Coop only, like info_player_coop.
*/
void SP_info_player_coop_lava(edict_t *self)
{
    if (!coop->value) {
        G_FreeEdict(self);
        return;
    }

    // the rerelease unsticks these (with the player's box - the spot's own
    // mins/maxs are zero)
    SpawnPoint_FixStuck(self);
}

void SP_info_player_coop(edict_t *self)
{
    if (!coop->value) {
        G_FreeEdict(self);
        return;
    }

    // [rerelease] runs SP_info_player_start: stuck fix and the N64 drop
    // (SP_FixCoopSpots below replaces the think on the maps it patches)
    SpawnPoint_Setup(self);

    if ((Q_stricmp(level.mapname, "jail2") == 0)   ||
        (Q_stricmp(level.mapname, "jail4") == 0)   ||
        (Q_stricmp(level.mapname, "mine1") == 0)   ||
        (Q_stricmp(level.mapname, "mine2") == 0)   ||
        (Q_stricmp(level.mapname, "mine3") == 0)   ||
        (Q_stricmp(level.mapname, "mine4") == 0)   ||
        (Q_stricmp(level.mapname, "lab") == 0)     ||
        (Q_stricmp(level.mapname, "boss1") == 0)   ||
        (Q_stricmp(level.mapname, "fact3") == 0)   ||
        (Q_stricmp(level.mapname, "biggun") == 0)  ||
        (Q_stricmp(level.mapname, "space") == 0)   ||
        (Q_stricmp(level.mapname, "command") == 0) ||
        (Q_stricmp(level.mapname, "power2") == 0) ||
        (Q_stricmp(level.mapname, "strike") == 0)) {
        // invoke one of our gross, ugly, disgusting hacks
        self->think = SP_FixCoopSpots;
        self->nextthink = level.framenum + 1;
    }
}


/*QUAKED info_player_intermission (1 0 1) (-16 -16 -24) (16 16 32)
The deathmatch intermission point will be at one of these
Use 'angles' instead of 'angle', so you can set pitch or roll as well as yaw.  'pitch yaw roll'
*/
void SP_info_player_intermission(void)
{
}


//=======================================================================


void player_pain(edict_t *self, edict_t *other, float kick, int damage)
{
    // player pain is handled at the end of the frame in P_DamageFeedback
}


bool IsFemale(edict_t *ent)
{
    char        *info;

    if (!ent->client)
        return false;

    info = Info_ValueForKey(ent->client->pers.userinfo, "gender");
    if (info[0] == 'f' || info[0] == 'F')
        return true;
    return false;
}

bool IsNeutral(edict_t *ent)
{
    char        *info;

    if (!ent->client)
        return false;

    info = Info_ValueForKey(ent->client->pers.userinfo, "gender");
    if (info[0] != 'f' && info[0] != 'F' && info[0] != 'm' && info[0] != 'M')
        return true;
    return false;
}

void ClientObituary(edict_t *self, edict_t *inflictor, edict_t *attacker)
{
    int         mod;
    char        *message;
    char        *message2;
    int         ff;

    if (coop->value && attacker->client)
        meansOfDeath |= MOD_FRIENDLY_FIRE;

    // Quake III's bots keep count of who killed whom, and with what (g_q3bot.c)
    if (deathmatch->value)
        BotEngine_Obituary(self, attacker, meansOfDeath);

    if (deathmatch->value || coop->value) {
        ff = meansOfDeath & MOD_FRIENDLY_FIRE;
        mod = meansOfDeath & ~MOD_FRIENDLY_FIRE;
        message = NULL;
        message2 = "";

        switch (mod) {
        case MOD_SUICIDE:
            message = "suicides";
            break;
        case MOD_FALLING:
            message = "cratered";
            break;
        case MOD_CRUSH:
            message = "was squished";
            break;
        case MOD_WATER:
            message = "sank like a rock";
            break;
        case MOD_SLIME:
            message = "melted";
            break;
        case MOD_LAVA:
            message = "does a back flip into the lava";
            break;
        case MOD_EXPLOSIVE:
        case MOD_BARREL:
            message = "blew up";
            break;
        case MOD_EXIT:
            message = "found a way out";
            break;
        case MOD_TARGET_LASER:
            message = "saw the light";
            break;
        case MOD_TARGET_BLASTER:
            message = "got blasted";
            break;
        case MOD_BOMB:
        case MOD_SPLASH:
        case MOD_TRIGGER_HURT:
            message = "was in the wrong place";
            break;
        }
        if (attacker == self) {
            const char *q3_message2;

            // Quake III's guns (g_q3weap.c), Quake's (g_q1weap.c)
            message = (char *)Q3W_Obituary(mod, true, &q3_message2, self);
            if (!message)
                message = (char *)Q1W_Obituary(mod, true, &q3_message2, self);
            if (!message) switch (mod) {
            case MOD_HELD_GRENADE:
                message = "tried to put the pin back in";
                break;
            case MOD_HG_SPLASH:
            case MOD_G_SPLASH:
                if (IsNeutral(self))
                    message = "tripped on its own grenade";
                else if (IsFemale(self))
                    message = "tripped on her own grenade";
                else
                    message = "tripped on his own grenade";
                break;
            case MOD_R_SPLASH:
                if (IsNeutral(self))
                    message = "blew itself up";
                else if (IsFemale(self))
                    message = "blew herself up";
                else
                    message = "blew himself up";
                break;
            case MOD_BFG_BLAST:
                message = "should have used a smaller gun";
                break;
            default:
                if (IsNeutral(self))
                    message = "killed itself";
                else if (IsFemale(self))
                    message = "killed herself";
                else
                    message = "killed himself";
                break;
            }
        }
        if (message) {
            gi.bprintf(PRINT_MEDIUM, "%s %s.\n", self->client->pers.netname, message);
            if (deathmatch->value)
                self->client->resp.score--;
            self->enemy = NULL;
            return;
        }

        self->enemy = attacker;
        if (attacker && attacker->client) {
            switch (mod) {
            case MOD_BLASTER:
                message = "was blasted by";
                break;
            case MOD_SHOTGUN:
                message = "was gunned down by";
                break;
            case MOD_SSHOTGUN:
                message = "was blown away by";
                message2 = "'s super shotgun";
                break;
            case MOD_MACHINEGUN:
                message = "was machinegunned by";
                break;
            case MOD_CHAINGUN:
                message = "was cut in half by";
                message2 = "'s chaingun";
                break;
            case MOD_GRENADE:
                message = "was popped by";
                message2 = "'s grenade";
                break;
            case MOD_G_SPLASH:
                message = "was shredded by";
                message2 = "'s shrapnel";
                break;
            case MOD_ROCKET:
                message = "ate";
                message2 = "'s rocket";
                break;
            case MOD_R_SPLASH:
                message = "almost dodged";
                message2 = "'s rocket";
                break;
            case MOD_HYPERBLASTER:
                message = "was melted by";
                message2 = "'s hyperblaster";
                break;
            // ROGUE - the ETF rifle, and the gun commander's chaingun
            case MOD_ETF_RIFLE:
                message = "was perforated by";
                message2 = "'s flechettes";
                break;
            case MOD_RAILGUN:
                message = "was railed by";
                break;
            case MOD_BFG_LASER:
                message = "saw the pretty lights from";
                message2 = "'s BFG";
                break;
            case MOD_BFG_BLAST:
                message = "was disintegrated by";
                message2 = "'s BFG blast";
                break;
            case MOD_BFG_EFFECT:
                message = "couldn't hide from";
                message2 = "'s BFG";
                break;
            case MOD_HANDGRENADE:
                message = "caught";
                message2 = "'s handgrenade";
                break;
            case MOD_HG_SPLASH:
                message = "didn't see";
                message2 = "'s handgrenade";
                break;
            case MOD_HELD_GRENADE:
                message = "feels";
                message2 = "'s pain";
                break;
            case MOD_TELEFRAG:
                message = "tried to invade";
                message2 = "'s personal space";
                break;
            }
            if (!message) {
                const char *q3_message2;

                // Quake III's guns (g_q3weap.c), Quake's (g_q1weap.c)
                message = (char *)Q3W_Obituary(mod, false, &q3_message2, self);
                if (!message)
                    message = (char *)Q1W_Obituary(mod, false, &q3_message2, self);
                if (message)
                    message2 = (char *)q3_message2;
            }
            if (message) {
                gi.bprintf(PRINT_MEDIUM, "%s %s %s%s\n", self->client->pers.netname, message, attacker->client->pers.netname, message2);
                if (deathmatch->value) {
                    if (ff)
                        attacker->client->resp.score--;
                    else
                        attacker->client->resp.score++;
                }
                // Quake III's "You fragged X / 2nd place with 5" (g_sp.c)
                SP_FragMessage(attacker, self);
                return;
            }
        }
    }

    gi.bprintf(PRINT_MEDIUM, "%s died.\n", self->client->pers.netname);
    if (deathmatch->value)
        self->client->resp.score--;
}


void Touch_Item(edict_t *ent, edict_t *other, cplane_t *plane, csurface_t *surf);

void TossClientWeapon(edict_t *self)
{
    gitem_t     *item;
    edict_t     *drop;
    bool        quad;
    float       spread;

    if (!deathmatch->value)
        return;

    item = self->client->pers.weapon;
    if (! self->client->pers.inventory[self->client->ammo_index])
        item = NULL;
    if (item && (strcmp(item->pickup_name, "Blaster") == 0))
        item = NULL;
    if (Q3W_KeepsOnDeath(item))     // Quake III's gauntlet and machinegun
        item = NULL;
    if (Q1W_KeepsOnDeath(item))     // Quake's axe and shotgun
        item = NULL;

    // Quake III's maps drop every running powerup, the quad too, by its own
    // rule (g_q3.c Q3_TossPowerups, below)
    if (!((int)(dmflags->value) & DF_QUAD_DROP) || Q3_DropsPowerups())
        quad = false;
    else
        quad = (self->client->quad_framenum > (level.framenum + 10));

    if (item && quad)
        spread = 22.5f;
    else
        spread = 0.0f;

    if (item) {
        self->client->v_angle[YAW] -= spread;
        drop = Drop_Item(self, item);
        self->client->v_angle[YAW] += spread;
        drop->spawnflags = DROPPED_PLAYER_ITEM;
    }

    if (quad) {
        self->client->v_angle[YAW] += spread;
        drop = Drop_Item(self, FindItemByClassname("item_quad"));
        self->client->v_angle[YAW] -= spread;
        drop->spawnflags |= DROPPED_PLAYER_ITEM;

        drop->touch = Touch_Item;
        drop->nextthink = self->client->quad_framenum;
        drop->think = G_FreeEdict;
    }

    Q3_TossPowerups(self);
}


/*
==================
LookAtKiller
==================
*/
void LookAtKiller(edict_t *self, edict_t *inflictor, edict_t *attacker)
{
    vec3_t      dir;

    if (attacker && attacker != world && attacker != self) {
        VectorSubtract(attacker->s.origin, self->s.origin, dir);
    } else if (inflictor && inflictor != world && inflictor != self) {
        VectorSubtract(inflictor->s.origin, self->s.origin, dir);
    } else {
        self->client->killer_yaw = self->s.angles[YAW];
        return;
    }

    if (dir[0])
        self->client->killer_yaw = RAD2DEG(atan2(dir[1], dir[0]));
    else {
        self->client->killer_yaw = 0;
        if (dir[1] > 0)
            self->client->killer_yaw = 90;
        else if (dir[1] < 0)
            self->client->killer_yaw = -90;
    }
    if (self->client->killer_yaw < 0)
        self->client->killer_yaw += 360;


}

/*
==================
player_die
==================
*/
/*
==================
RemoveAttackingPainDaemons

ROGUE (p_client.cpp): free every disruptor "pain daemon" still chewing on
this entity, so a dead player stops taking tracker damage.
==================
*/
static void RemoveAttackingPainDaemons(edict_t *self)
{
    edict_t *tracker = NULL;

    while ((tracker = G_Find(tracker, FOFS(classname), "pain daemon")) != NULL) {
        if (tracker->enemy == self)
            G_FreeEdict(tracker);
    }

    if (self->client)
        self->client->tracker_pain_framenum = 0;
}

void player_die(edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point)
{
    int     n;

    VectorClear(self->avelocity);

    self->takedamage = DAMAGE_YES;
    self->movetype = MOVETYPE_TOSS;

    self->s.modelindex2 = 0;    // remove linked weapon model

    self->s.angles[0] = 0;
    self->s.angles[2] = 0;

    self->s.sound = 0;
    self->client->weapon_sound = 0;

    self->maxs[2] = -8;

//  self->solid = SOLID_NOT;
    self->svflags |= SVF_DEADMONSTER;

    if (!self->deadflag) {
        self->client->respawn_framenum = level.framenum + 1.0f * BASE_FRAMERATE;
        LookAtKiller(self, inflictor, attacker);
        self->client->ps.pmove.pm_type = PM_DEAD;
        ClientObituary(self, inflictor, attacker);
        SP_PlayerKilled(self, inflictor, attacker);    // the campaign's rewards
        CTF_PlayerDied(self, attacker);    // drops the flag and tech, before the inventory goes
        TA_PlayerDied(self);    // Team Arena: the powerup home, a skull out, a held kamikaze
        TossClientWeapon(self);
        if (deathmatch->value)
            Cmd_Help_f(self);       // show scores

        // clear inventory
        // this is kind of ugly, but it's how we want to handle keys in coop
        for (n = 0; n < game.num_items; n++) {
            if (coop->value && itemlist[n].flags & IT_KEY)
                self->client->resp.coop_respawn.inventory[n] = self->client->pers.inventory[n];
            self->client->pers.inventory[n] = 0;
        }
    }

    // remove powerups
    self->client->quad_framenum = 0;
    self->client->double_framenum = 0;
    self->client->quadfire_framenum = 0;
    self->client->invincible_framenum = 0;
    self->client->breather_framenum = 0;
    self->client->enviro_framenum = 0;
    Q3_ClearPowerups(self->client);     // haste, regen, flight, battle suit: Quake III clears them at death
    self->flags &= ~FL_POWER_ARMOR;

    // ROGUE (p_client.cpp): the cloak goes too, and an owned sphere is told
    // its owner died - vengeance and hunter die unless they are attacking,
    // the defender always does
    self->client->invisible_framenum = 0;

    if (self->client->owned_sphere && self->client->owned_sphere->inuse &&
        self->client->owned_sphere->die) {
        edict_t *sphere = self->client->owned_sphere;

        sphere->die(sphere, self, self, 0, vec3_origin);
    }

    // killed by the tracker: GIB!
    if (meansOfDeath == MOD_TRACKER) {
        self->health = -100;
        damage = 400;
    }

    // make sure no trackers are still hurting us
    if (self->client->tracker_pain_framenum)
        RemoveAttackingPainDaemons(self);

    if (Q3_GibStyle(self) && Q3_GibDeath(self->health)) {
        // Quake III's gibs: the clients throw them (g_q3.c)
        Q3_GibEntity(self);
    } else if (self->health < -40) {
        // gib
        gi.sound(self, CHAN_BODY, gi.soundindex("misc/udeath.wav"), 1, ATTN_NORM, 0);
        for (n = 0; n < 4; n++)
            ThrowGib(self, "models/objects/gibs/sm_meat/tris.md2", damage, GIB_ORGANIC);
        ThrowClientHead(self, damage);

        self->takedamage = DAMAGE_NO;
    } else {
        // normal death
        if (!self->deadflag) {
            static int i;

            i = (i + 1) % 3;
            // start a death animation
            self->client->anim_priority = ANIM_DEATH;
            if (self->client->ps.pmove.pm_flags & PMF_DUCKED) {
                self->s.frame = FRAME_crdeath1 - 1;
                self->client->anim_end = FRAME_crdeath5;
            } else switch (i) {
                case 0:
                    self->s.frame = FRAME_death101 - 1;
                    self->client->anim_end = FRAME_death106;
                    break;
                case 1:
                    self->s.frame = FRAME_death201 - 1;
                    self->client->anim_end = FRAME_death206;
                    break;
                case 2:
                    self->s.frame = FRAME_death301 - 1;
                    self->client->anim_end = FRAME_death308;
                    break;
                }
            gi.sound(self, CHAN_VOICE, gi.soundindex(va("*death%i.wav", (Q_rand() % 4) + 1)), 1, ATTN_NORM, 0);
        }
    }

    self->deadflag = DEAD_DEAD;

    gi.linkentity(self);
}

//=======================================================================

/*
==============
Player_GiveStartItems

[Paril-KEX] worldspawn "start_items": "classname [count];classname [count];..."
Each entry is handed over through the item's own pickup, as a dropped item so
nothing respawns and weapons come without their bonus ammo; a count of 0
takes the item away. mgu1m2-mgu1m5 and mgu4trial use it to hand a player
who starts there the weapons the unit expects.
==============
*/
static void Player_GiveStartItems(edict_t *ent, const char *ptr)
{
    char        entry[MAX_TOKEN_CHARS];
    char        item_name[MAX_QPATH];
    const char  *p, *token;
    gitem_t     *item;
    edict_t     *dummy;
    size_t      len;
    int         count;

    while (*ptr) {
        // split off the next ';'-separated entry
        len = strcspn(ptr, ";");
        if (len >= sizeof(entry))
            len = sizeof(entry) - 1;
        memcpy(entry, ptr, len);
        entry[len] = 0;
        ptr += strcspn(ptr, ";");
        if (*ptr == ';')
            ptr++;

        p = entry;
        token = COM_Parse(&p);
        if (!*token)
            continue;
        Q_strlcpy(item_name, token, sizeof(item_name));

        item = FindItemByClassname(item_name);
        if (!item || !item->pickup) {
            gi.dprintf("Invalid start_items entry: %s\n", item_name);
            continue;
        }

        count = 1;
        token = COM_Parse(&p);
        if (*token)
            count = atoi(token);

        if (count == 0) {
            ent->client->pers.inventory[ITEM_INDEX(item)] = 0;
            continue;
        }

        dummy = G_Spawn();
        dummy->item = item;
        dummy->count = count;
        dummy->spawnflags |= DROPPED_ITEM;
        item->pickup(dummy, ent);
        G_FreeEdict(dummy);
    }
}

/*
==============
InitClientPersistant

This is only called when the game first initializes in single player,
but is called after each death and level change in deathmatch
==============
*/
void InitClientPersistant(gclient_t *client)
{
	gitem_t     *item;
	// Quake III's guns for this player? (g_q3weap.c) Asked of the userinfo
	// before it goes: PutClientInServer puts it back after.
	bool        q3_weapons = Q3W_ClientQ3(client);
	bool        q1_weapons = Q1W_ClientQ1(client);     // Quake's, likewise (g_q1weap.c)

	memset(&client->pers, 0, sizeof(client->pers));

	item = FindItem("Blaster");
	client->pers.selected_item = ITEM_INDEX(item);
	client->pers.inventory[client->pers.selected_item] = 1;

	client->pers.weapon = item;

	if (sv_flaregun->integer > 0)
	{
		// Q2RTX: Spawn with a flare gun and some grenades to use with it.
		// Flare gun is new and not found anywhere in the game as a pickup item.
		gitem_t* item_flareg = FindItem("Flare Gun");
		if (item_flareg)
		{
			client->pers.inventory[ITEM_INDEX(item_flareg)] = 1;

			if (sv_flaregun->integer == 2)
			{
				gitem_t* item_grenades = FindItem("Grenades");
				client->pers.inventory[ITEM_INDEX(item_grenades)] = 5;
			}
		}
	}

    // [rerelease] the compass is not placed in any map - the rerelease hands it
    // to you outside deathmatch and it lives on the item wheel. Gated on
    // M_RereleaseGame() so the original campaign is untouched.
    if (M_RereleaseGame() && !deathmatch->value) {
        gitem_t *item_compass = FindItem("Compass");

        if (item_compass)
            client->pers.inventory[ITEM_INDEX(item_compass)] = 1;
    }

    // CTF: the grappling hook
    CTF_GivePersistant(client);

    client->pers.health         = 100;
    client->pers.max_health     = 100;

    client->pers.max_bullets    = 200;
    client->pers.max_shells     = 100;
    client->pers.max_rockets    = 50;
    client->pers.max_grenades   = 50;
    client->pers.max_cells      = 200;
    client->pers.max_slugs      = 50;
    client->pers.max_magslug    = 50;
    client->pers.max_tesla      = 5;
    client->pers.max_disruptor  = 100;
    client->pers.max_trap       = 5;
    client->pers.max_flechettes = 200;
    client->pers.max_prox       = 50;
    client->pers.max_q3_lightning = 200;
    client->pers.max_q3_bfg     = 200;
    client->pers.max_q3_nails   = 200;
    client->pers.max_q3_mines   = 200;
    client->pers.max_q3_belt    = 200;

    // Quake III's guns: Quake III's spawn (g_q3weap.c). Otherwise, on a
    // Quake III map, the spawn weapons the bot match menu chose (g_q3.c)
    if (q3_weapons)
        Q3W_GiveSpawnKit(client);
    else if (q1_weapons)
        Q1W_GiveSpawnKit(client);   // Quake's axe and shotgun (g_q1weap.c)
    else
        Q3_GiveSpawnKit(client);

    client->pers.connected = true;

    // [Paril-KEX] worldspawn start_items, given at the same point the
    // rerelease does: whenever the persistant data is rebuilt from scratch -
    // a new game, a CLEAR_INVENTORY unit exit (ExitLevel zeroes pers, so the
    // next map's PutClientInServer lands here), and deathmatch respawns.
    // The pickups need the player edict; it is attached to the client by the
    // time any caller gets here.
    if (level.start_items && *level.start_items) {
        edict_t *ent = g_edicts + 1 + (client - game.clients);

        if (ent->client == client)
            Player_GiveStartItems(ent, level.start_items);
    }
}


void InitClientResp(gclient_t *client)
{
    int team = client->resp.team;   // teamplay: kept, see client_respawn_t

    memset(&client->resp, 0, sizeof(client->resp));
    client->resp.enterframe = level.framenum;
    client->resp.coop_respawn = client->pers;
    client->resp.team = team;
}

/*
==================
SaveClientData

Some information that should be persistant, like health,
is still stored in the edict structure, so it needs to
be mirrored out to the client structure before all the
edicts are wiped.
==================
*/
void SaveClientData(void)
{
    int     i;
    edict_t *ent;

    for (i = 0 ; i < game.maxclients ; i++) {
        ent = &g_edicts[1 + i];
        if (!ent->inuse)
            continue;
        game.clients[i].pers.health = ent->health;
        game.clients[i].pers.max_health = ent->max_health;
        game.clients[i].pers.savedFlags = (ent->flags & (FL_GODMODE | FL_NOTARGET | FL_POWER_ARMOR | FL_UNLIMITED_AMMO));
        if (coop->value)
            game.clients[i].pers.score = ent->client->resp.score;
    }
}

void FetchClientEntData(edict_t *ent)
{
    ent->health = ent->client->pers.health;
    ent->max_health = ent->client->pers.max_health;
    ent->flags |= ent->client->pers.savedFlags;
    if (coop->value)
        ent->client->resp.score = ent->client->pers.score;
}



/*
=======================================================================

  SelectSpawnPoint

=======================================================================
*/

/*
================
PlayersRangeFromSpot

Returns the distance to the nearest player from the given spot
================
*/
float   PlayersRangeFromSpot(edict_t *spot)
{
    edict_t *player;
    float   bestplayerdistance;
    vec3_t  v;
    int     n;
    float   playerdistance;


    bestplayerdistance = 9999999;

    for (n = 1; n <= maxclients->value; n++) {
        player = &g_edicts[n];

        if (!player->inuse)
            continue;

        if (player->health <= 0)
            continue;

        VectorSubtract(spot->s.origin, player->s.origin, v);
        playerdistance = VectorLength(v);

        if (playerdistance < bestplayerdistance)
            bestplayerdistance = playerdistance;
    }

    return bestplayerdistance;
}

/*
================
SelectRandomDeathmatchSpawnPoint

go to a random point, but NOT the two points closest
to other players
================
*/
// the player SelectSpawnPoint is placing, for SpotAllowed
static edict_t *spawn_for;
// and where it put them: a Quake III spot fires its targets
static edict_t *spawn_spot;

// Quake III's nobots / nohumans (g_q3.c keeps them in the spot's spawnflags)
static bool SpotAllowed(const edict_t *spot)
{
    bool bot;

    if (!spawn_for || !(spot->spawnflags & (Q3_SPOT_NOBOTS | Q3_SPOT_NOHUMANS)))
        return true;
    bot = Bot_IsBot(spawn_for);
    if ((spot->spawnflags & Q3_SPOT_NOBOTS) && bot)
        return false;
    if ((spot->spawnflags & Q3_SPOT_NOHUMANS) && !bot)
        return false;
    return true;
}

static edict_t *NextDeathmatchSpot(edict_t *spot)
{
    while ((spot = G_Find(spot, FOFS(classname), "info_player_deathmatch")) != NULL)
        if (SpotAllowed(spot))
            return spot;
    return NULL;
}

/* A live player stands on the spot: spawning there telefrags them (Quake
   III's SpotWouldTelefrag). Two player boxes meet when their centres are
   within 32 across and 56 up; 64 either way covers both, with the 9 unit
   spawn lift. */
#define SPOT_TELEFRAG_RANGE     64

static bool SpotOccupied(edict_t *spot)
{
    return PlayersRangeFromSpot(spot) < SPOT_TELEFRAG_RANGE;
}

// the spots a random pick may take: not `skip1` / `skip2`, and not one a
// live player is standing on unless `occupied` allows it
static bool SpotPickable(edict_t *spot, edict_t *skip1, edict_t *skip2, bool occupied)
{
    if (spot == skip1 || spot == skip2)
        return false;
    return occupied || !SpotOccupied(spot);
}

/* A random spot, not the two nearest to a player and never one a player is
   standing on.

   Vanilla Quake II only kept off the two nearest, so with three or more
   players on spots a new one could land on any of the others. Its note of
   the two nearest also lost one: a nearer spot found later replaced the
   nearest without moving it down to second, so a player who had stepped a
   little off their spot could lose it from the pair. A bot match on q3dm17
   telefragged the host on joining, twice in a row (Matt, 2026-11-19: "me and
   all the bots start on the same deathmatch start"; his log: "MinusHuman1
   tried to invade Razor 2's personal space" as the second bot came in).

   When every spot but the two nearest has someone on it, the two nearest are
   allowed back if free; when every spot is taken, any spot will do (the
   telefrag meltdown Quake II always had then). */
edict_t *SelectRandomDeathmatchSpawnPoint(void)
{
    edict_t *spot, *spot1, *spot2;
    int     count = 0, pickable;
    int     selection, pass;
    float   range, range1, range2;

    spot = NULL;
    range1 = range2 = 99999;
    spot1 = spot2 = NULL;

    while ((spot = NextDeathmatchSpot(spot)) != NULL) {
        count++;
        range = PlayersRangeFromSpot(spot);
        if (range < range1) {
            // the old nearest is now the second nearest
            range2 = range1;
            spot2 = spot1;
            range1 = range;
            spot1 = spot;
        } else if (range < range2) {
            range2 = range;
            spot2 = spot;
        }
    }

    if (!count)
        return NULL;

    if (count <= 2)
        spot1 = spot2 = NULL;

    // 0: free and not the two nearest; 1: free; 2: anything
    for (pass = 0; pass < 3; pass++) {
        edict_t *skip1 = pass ? NULL : spot1;
        edict_t *skip2 = pass ? NULL : spot2;
        bool    occupied = pass == 2;

        pickable = 0;
        spot = NULL;
        while ((spot = NextDeathmatchSpot(spot)) != NULL)
            if (SpotPickable(spot, skip1, skip2, occupied))
                pickable++;
        if (!pickable)
            continue;

        selection = Q_rand_uniform(pickable);
        spot = NULL;
        while ((spot = NextDeathmatchSpot(spot)) != NULL)
            if (SpotPickable(spot, skip1, skip2, occupied) && !selection--)
                return spot;
    }

    return NextDeathmatchSpot(NULL);
}

/*
================
SelectFarthestDeathmatchSpawnPoint

================
*/
edict_t *SelectFarthestDeathmatchSpawnPoint(void)
{
    edict_t *bestspot;
    float   bestdistance, bestplayerdistance;
    edict_t *spot;


    spot = NULL;
    bestspot = NULL;
    bestdistance = 0;
    while ((spot = NextDeathmatchSpot(spot)) != NULL) {
        bestplayerdistance = PlayersRangeFromSpot(spot);

        if (bestplayerdistance > bestdistance) {
            bestspot = spot;
            bestdistance = bestplayerdistance;
        }
    }

    if (bestspot) {
        return bestspot;
    }

    // if there is a player just spawned on each and every start spot
    // we have no choice to turn one into a telefrag meltdown
    spot = NextDeathmatchSpot(NULL);

    return spot;
}

edict_t *SelectDeathmatchSpawnPoint(void)
{
    edict_t *spot;

    if ((int)(dmflags->value) & DF_SPAWN_FARTHEST)
        spot = SelectFarthestDeathmatchSpawnPoint();
    else
        spot = SelectRandomDeathmatchSpawnPoint();

    // every spot barred to this kind of player: any spot at all
    if (!spot && spawn_for) {
        edict_t *saved = spawn_for;

        spawn_for = NULL;
        spot = SelectDeathmatchSpawnPoint();
        spawn_for = saved;
    }
    return spot;
}

/*
================
SelectInitialSpawnPoint

Quake III's: the host's first spawn on a map is at the spot marked INITIAL -
q3dm0's intro room, the start of most of its arenas - unless someone is
standing on it. Its team games (CTF) have their own spots and skip this.
================
*/
static edict_t *SelectInitialSpawnPoint(edict_t *ent)
{
    edict_t     *spot = NULL;
    const char  *ip;

    if (!level.q3map || G_CTF() || Bot_IsBot(ent) || ent->client->resp.q3_spawned)
        return NULL;
    ent->client->resp.q3_spawned = true;

    // Quake III's localClient: the one playing on this machine
    ip = Info_ValueForKey(ent->client->pers.userinfo, "ip");
    if (dedicated->value || Q_strncasecmp(ip, "loopback", 8))
        return NULL;

    while ((spot = NextDeathmatchSpot(spot)) != NULL)
        if (spot->spawnflags & Q3_SPOT_INITIAL)
            break;
    if (spot && PlayersRangeFromSpot(spot) < 64)
        return NULL;    // SpotWouldTelefrag: a random spot instead
    return spot;
}


edict_t *SelectCoopSpawnPoint(edict_t *ent)
{
    int     index;
    edict_t *spot = NULL;
    char    *target;

    index = ent->client - game.clients;

    // player 0 starts in normal player spawn point
    if (!index)
        return NULL;

    spot = NULL;

    // assume there are four coop spots at each spawnpoint
    while (1) {
        spot = G_Find(spot, FOFS(classname), "info_player_coop");
        if (!spot)
            return NULL;    // we didn't have enough...

        target = spot->targetname;
        if (!target)
            target = "";
        if (Q_stricmp(game.spawnpoint, target) == 0) {
            // this is a coop spawn point for one of the clients here
            index--;
            if (!index)
                return spot;        // this is it
        }
    }


    return spot;
}


/*
===========
SelectSpawnPoint

Chooses a player start, deathmatch start, coop start, etc
============
*/
void    SelectSpawnPoint(edict_t *ent, vec3_t origin, vec3_t angles)
{
    edict_t *spot = NULL;

    // a co-op bot: beside a person, not on a start someone may stand on
    // (g_bot.c CO-OP)
    if (Bot_CoopSpawnSpot(ent, origin, angles)) {
        spawn_spot = NULL;
        return;
    }

    spawn_for = ent;
    if (G_CTF())
        spot = CTF_SpawnPoint(ent);
    if (spot)
        ;
    else if (deathmatch->value) {
        spot = SelectInitialSpawnPoint(ent);
        if (!spot)
            spot = SelectDeathmatchSpawnPoint();
    } else if (coop->value)
        spot = SelectCoopSpawnPoint(ent);
    spawn_for = NULL;

    // find a single player start spot
    if (!spot) {
        while ((spot = G_Find(spot, FOFS(classname), "info_player_start")) != NULL) {
            if (!game.spawnpoint[0] && !spot->targetname)
                break;

            if (!game.spawnpoint[0] || !spot->targetname)
                continue;

            if (Q_stricmp(game.spawnpoint, spot->targetname) == 0)
                break;
        }

        // No spawnpoint matched by name.  Vanilla only falls back when the
        // requested name was EMPTY and calls gi.error otherwise - which kills
        // the game on a perfectly good rerelease map: base2 exits with
        // "eou1_.cin+*bunk1$start", but bunk1 only carries info_player_starts
        // named "ware1"/"ware2" plus one unnamed.  The rerelease degrades
        // instead (SelectSingleSpawnPoint in src/rerelease/p_client.cpp):
        // prefer an untargeted start, then any start at all.
        if (!spot) {
            while ((spot = G_Find(spot, FOFS(classname), "info_player_start")) != NULL)
                if (!spot->targetname)
                    break;

            if (!spot)
                spot = G_Find(NULL, FOFS(classname), "info_player_start");

            if (spot && game.spawnpoint[0])
                gi.dprintf("Couldn't find spawn point %s, using %s instead\n",
                           game.spawnpoint, vtos(spot->s.origin));

            // only a map with no player start at all is genuinely unplayable
            if (!spot)
                gi.error("Couldn't find spawn point %s", game.spawnpoint);
        }
    }


    VectorCopy(spot->s.origin, origin);

    // Vanilla lifts the spawn 9 units to keep the player clear of the floor,
    // and the base maps are authored around that. The rerelease does not lift
    // at all, and its maps put info_player_start at the exact player origin -
    // mgu1m1's drop pod is only 64 units tall against a 56 unit player, so the
    // lift buries your head in the pod ceiling. Lift only if the player fits.
    {
        static const vec3_t p_mins = { -16, -16, -24 };
        static const vec3_t p_maxs = {  16,  16,  32 };
        vec3_t  lifted;
        trace_t tr;

        VectorCopy(origin, lifted);
        lifted[2] += 9;

        tr = gi.trace(lifted, p_mins, p_maxs, lifted, NULL, MASK_PLAYERSOLID);
        if (!tr.startsolid && !tr.allsolid)
            VectorCopy(lifted, origin);
    }

    VectorCopy(spot->s.angles, angles);
    spawn_spot = spot;
}

//======================================================================


void InitBodyQue(void)
{
    int     i;
    edict_t *ent;

    level.body_que = 0;
    for (i = 0; i < BODY_QUEUE_SIZE ; i++) {
        ent = G_Spawn();
        ent->classname = "bodyque";
    }
}

void body_die(edict_t *self, edict_t *inflictor, edict_t *attacker, int damage, vec3_t point)
{
    int n;

    if (Q3_GibStyle(self)) {
        if (self->health <= -40)
            Q3_GibEntity(self);
        return;
    }

    if (self->health < -40) {
        gi.sound(self, CHAN_BODY, gi.soundindex("misc/udeath.wav"), 1, ATTN_NORM, 0);
        for (n = 0; n < 4; n++)
            ThrowGib(self, "models/objects/gibs/sm_meat/tris.md2", damage, GIB_ORGANIC);
        self->s.origin[2] -= 48;
        ThrowClientHead(self, damage);
        self->takedamage = DAMAGE_NO;
    }
}

void CopyToBodyQue(edict_t *ent)
{
    edict_t     *body;

    gi.unlinkentity(ent);

    // grab a body que and cycle to the next one
    body = &g_edicts[game.maxclients + level.body_que + 1];
    level.body_que = (level.body_que + 1) % BODY_QUEUE_SIZE;

    // send an effect on the removed body
    if (body->s.modelindex) {
        gi.WriteByte(svc_temp_entity);
        gi.WriteByte(TE_BLOOD);
        gi.WritePosition(body->s.origin);
        gi.WriteDir(vec3_origin);
        gi.multicast(body->s.origin, MULTICAST_PVS);
    }

    gi.unlinkentity(body);
    body->s = ent->s;
    body->s.number = body - g_edicts;
    body->s.event = EV_OTHER_TELEPORT;

    body->svflags = ent->svflags;
    VectorCopy(ent->mins, body->mins);
    VectorCopy(ent->maxs, body->maxs);
    VectorCopy(ent->absmin, body->absmin);
    VectorCopy(ent->absmax, body->absmax);
    VectorCopy(ent->size, body->size);
    VectorCopy(ent->velocity, body->velocity);
    VectorCopy(ent->avelocity, body->avelocity);
    body->solid = ent->solid;
    body->clipmask = ent->clipmask;
    body->owner = ent->owner;
    body->movetype = ent->movetype;
    body->groundentity = ent->groundentity;

    body->die = body_die;
    body->takedamage = DAMAGE_YES;

    gi.linkentity(body);
}

void respawn(edict_t *self)
{
    if (deathmatch->value || coop->value) {
        // spectator's don't leave bodies
        if (self->movetype != MOVETYPE_NOCLIP)
            CopyToBodyQue(self);
        self->svflags &= ~SVF_NOCLIENT;
        PutClientInServer(self);

        // add a teleportation effect
        self->s.event = EV_PLAYER_TELEPORT;

        // hold in place briefly
        self->client->ps.pmove.pm_flags = PMF_TIME_TELEPORT;
        self->client->ps.pmove.pm_time = 14;

        self->client->respawn_framenum = level.framenum;

        return;
    }

    // restart the entire server
    gi.AddCommandString("pushmenu loadgame\n");
}

/*
 * only called when pers.spectator changes
 * note that resp.spectator should be the opposite of pers.spectator here
 */
void spectator_respawn(edict_t *ent)
{
    int i, numspec;

    // if the user wants to become a spectator, make sure he doesn't
    // exceed max_spectators

    if (ent->client->pers.spectator) {
        char *value = Info_ValueForKey(ent->client->pers.userinfo, "spectator");
        if (*spectator_password->string &&
            strcmp(spectator_password->string, "none") &&
            strcmp(spectator_password->string, value)) {
            gi.cprintf(ent, PRINT_HIGH, "Spectator password incorrect.\n");
            ent->client->pers.spectator = false;
            gi.WriteByte(svc_stufftext);
            gi.WriteString("spectator 0\n");
            gi.unicast(ent, true);
            return;
        }

        // count spectators
        for (i = 1, numspec = 0; i <= maxclients->value; i++)
            if (g_edicts[i].inuse && g_edicts[i].client->pers.spectator)
                numspec++;

        if (numspec >= maxspectators->value) {
            gi.cprintf(ent, PRINT_HIGH, "Server spectator limit is full.");
            ent->client->pers.spectator = false;
            // reset his spectator var
            gi.WriteByte(svc_stufftext);
            gi.WriteString("spectator 0\n");
            gi.unicast(ent, true);
            return;
        }
    } else {
        // he was a spectator and wants to join the game
        // he must have the right password
        char *value = Info_ValueForKey(ent->client->pers.userinfo, "password");
        if (*password->string && strcmp(password->string, "none") &&
            strcmp(password->string, value)) {
            gi.cprintf(ent, PRINT_HIGH, "Password incorrect.\n");
            ent->client->pers.spectator = true;
            gi.WriteByte(svc_stufftext);
            gi.WriteString("spectator 1\n");
            gi.unicast(ent, true);
            return;
        }
    }

    // clear client on respawn
    ent->client->resp.score = ent->client->pers.score = 0;

    ent->svflags &= ~SVF_NOCLIENT;
    PutClientInServer(ent);

    // add a teleportation effect
    if (!ent->client->pers.spectator)  {
        // send effect
        gi.WriteByte(svc_muzzleflash);
        gi.WriteShort(ent - g_edicts);
        gi.WriteByte(MZ_LOGIN);
        gi.multicast(ent->s.origin, MULTICAST_PVS);

        // hold in place briefly
        ent->client->ps.pmove.pm_flags = PMF_TIME_TELEPORT;
        ent->client->ps.pmove.pm_time = 14;
    }

    ent->client->respawn_framenum = level.framenum;

    if (ent->client->pers.spectator)
        gi.bprintf(PRINT_HIGH, "%s has moved to the sidelines\n", ent->client->pers.netname);
    else
        gi.bprintf(PRINT_HIGH, "%s joined the game\n", ent->client->pers.netname);
}

//==============================================================


/*
===========
PutClientInServer

Called when a player connects to a server or respawns in
a deathmatch.
============
*/
void PutClientInServer(edict_t *ent)
{
    vec3_t  mins = { -16, -16, -24};
    vec3_t  maxs = {16, 16, 32};
    int     index;
    vec3_t  spawn_origin, spawn_angles;
    gclient_t   *client;
    int     i;
    client_persistant_t saved;
    client_respawn_t    resp;

    // the client's inventory copy is cleared with its state on every
    // level load, so forget what we think it already has
    G_ResetInventoryTracking(ent);

    CTF_PlayerResetGrapple(ent);

    // find a spawn point
    // do it before setting health back up, so farthest
    // ranging doesn't count this client
    SelectSpawnPoint(ent, spawn_origin, spawn_angles);

    index = ent - g_edicts - 1;
    client = ent->client;

    // deathmatch wipes most client data every spawn
    if (deathmatch->value) {
        char        userinfo[MAX_INFO_STRING];

        resp = client->resp;
        memcpy(userinfo, client->pers.userinfo, sizeof(userinfo));
        InitClientPersistant(client);
        SP_SpawnHealth(ent);    // a campaign bot's handicap (g_sp.c)
        ClientUserinfoChanged(ent, userinfo);
    } else {
//      int         n;
        char        userinfo[MAX_INFO_STRING];

        resp = client->resp;
        memcpy(userinfo, client->pers.userinfo, sizeof(userinfo));
        // this is kind of ugly, but it's how we want to handle keys in coop
//      for (n = 0; n < game.num_items; n++)
//      {
//          if (itemlist[n].flags & IT_KEY)
//              resp.coop_respawn.inventory[n] = client->pers.inventory[n];
//      }
        resp.coop_respawn.game_helpchanged = client->pers.game_helpchanged;
        resp.coop_respawn.helpchanged = client->pers.helpchanged;
        client->pers = resp.coop_respawn;
        ClientUserinfoChanged(ent, userinfo);
        if (resp.score > client->pers.score)
            client->pers.score = resp.score;
    } 

    // clear everything but the persistant data
    saved = client->pers;
    memset(client, 0, sizeof(*client));
    client->pers = saved;
    if (client->pers.health <= 0)
        InitClientPersistant(client);
    client->resp = resp;

    // copy some data from the client to the entity
    FetchClientEntData(ent);

    // clear entity values
    ent->groundentity = NULL;
    ent->client = &game.clients[index];
    ent->takedamage = DAMAGE_AIM;
    ent->movetype = MOVETYPE_WALK;
    // The Doom 3 map viewer ("map d3/<map>", common/bsp_d3.c): Doom 3's world
    // has no brushes in Quake II's game, nothing to stand on - the player flies.
    // Doom 3's own game code, when it runs, does its own collision.
    if (!Q_strncasecmp(level.mapname, "d3/", 3) || !Q_strncasecmp(level.mapname, "d3xp/", 5))
        ent->movetype = MOVETYPE_NOCLIP;
    ent->viewheight = 22;
    ent->inuse = true;
    ent->classname = "player";
    ent->mass = 200;
    ent->solid = SOLID_BBOX;
    ent->deadflag = DEAD_NO;
    ent->air_finished_framenum = level.framenum + 12 * BASE_FRAMERATE;
    ent->clipmask = MASK_PLAYERSOLID;
    ent->model = "players/male/tris.md2";
    ent->pain = player_pain;
    ent->die = player_die;
    ent->waterlevel = 0;
    ent->watertype = 0;
    ent->flags &= ~FL_NO_KNOCKBACK;
    ent->svflags &= ~SVF_DEADMONSTER;

    VectorCopy(mins, ent->mins);
    VectorCopy(maxs, ent->maxs);
    VectorClear(ent->velocity);

    // clear playerstate values
    memset(&ent->client->ps, 0, sizeof(client->ps));

    for (i = 0; i < 3; i++) {
        client->ps.pmove.origin[i] = COORD2SHORT(spawn_origin[i]);
    }

    if (deathmatch->value && ((int)dmflags->value & DF_FIXED_FOV)) {
        client->ps.fov = 90;
    } else {
        client->ps.fov = atoi(Info_ValueForKey(client->pers.userinfo, "fov"));
        if (client->ps.fov < 1)
            client->ps.fov = 90;
        else if (client->ps.fov > 160)
            client->ps.fov = 160;
    }

    client->ps.gunindex = gi.modelindex(client->pers.weapon->view_model);

    // clear entity state values
    ent->s.sound = 0;
    ent->s.effects = 0;
    ent->s.renderfx = 0;
    ent->s.modelindex = 255;        // will use the skin specified model
    ent->s.modelindex2 = 255;       // custom gun model
    // sknum is player num and weapon number
    // weapon number will be added in changeweapon
    ent->s.skinnum = ent - g_edicts - 1;

    ent->s.frame = 0;
    VectorCopy(spawn_origin, ent->s.origin);
    ent->s.origin[2] += 1;  // make sure off ground
    VectorCopy(ent->s.origin, ent->s.old_origin);

    // set the delta angle
    for (i = 0 ; i < 3 ; i++) {
        client->ps.pmove.delta_angles[i] = ANGLE2SHORT(spawn_angles[i] - client->resp.cmd_angles[i]);
    }

    ent->s.angles[PITCH] = 0;
    ent->s.angles[YAW] = spawn_angles[YAW];
    ent->s.angles[ROLL] = 0;
    VectorCopy(ent->s.angles, client->ps.viewangles);
    VectorCopy(ent->s.angles, client->v_angle);

    // spawn a spectator
    if (client->pers.spectator) {
        client->chase_target = NULL;

        client->resp.spectator = true;

        ent->movetype = MOVETYPE_NOCLIP;
        ent->solid = SOLID_NOT;
        ent->svflags |= SVF_NOCLIENT;
        ent->client->ps.gunindex = 0;
        gi.linkentity(ent);
        return;
    } else
        client->resp.spectator = false;

    // a co-op bot never telefrags: with no room beside anyone it shares a
    // start rather than kill the person on it (g_bot.c CO-OP)
    if (!(coop->value && !deathmatch->value && Bot_IsBot(ent)) && !KillBox(ent)) {
        // could't spawn in?
    }

    gi.linkentity(ent);

    // force the current weapon up
    client->newweapon = client->pers.weapon;
    ChangeWeapon(ent);

    // Quake III's ClientSpawn: a spot's targets fire on whoever spawns there
    // (q3dm10's target_give hands out its weapons this way)
    if (level.q3map && spawn_spot && spawn_spot->inuse && spawn_spot->target &&
        !strcmp(spawn_spot->classname, "info_player_deathmatch"))
        G_UseTargets(spawn_spot, ent);
    spawn_spot = NULL;
}

/*
=====================
ClientBeginDeathmatch

A client has just connected to the server in
deathmatch mode, so clear everything out before starting them.
=====================
*/
void ClientBeginDeathmatch(edict_t *ent)
{
    G_InitEdict(ent);

    InitClientResp(ent->client);

    // teamplay: onto the smaller team, before the skin is set below
    Team_Assign(ent);

    // locate ent at a spawn point
    PutClientInServer(ent);

    if (level.intermission_framenum) {
        MoveClientToIntermission(ent);
    } else {
        // send effect
        gi.WriteByte(svc_muzzleflash);
        gi.WriteShort(ent - g_edicts);
        gi.WriteByte(MZ_LOGIN);
        gi.multicast(ent->s.origin, MULTICAST_PVS);
    }

    gi.bprintf(PRINT_HIGH, "%s entered the game\n", ent->client->pers.netname);

    // make sure all view stuff is valid
    ClientEndServerFrame(ent);
}


/*
===========
ClientBegin

called when a client has finished connecting, and is ready
to be placed into the game.  This will happen every level load.
============
*/
void ClientBegin(edict_t *ent)
{
    int     i;

    ent->client = game.clients + (ent - g_edicts - 1);

    // a Quake 1 demo: the player watches it (g_q1demo.c)
    if (Q1Demo_Active()) {
        Q1Demo_ClientBegin(ent);
        return;
    }

    // a Quake III demo: the player sees it through the recorded player's eyes (g_q3demo.c)
    if (Q3Demo_Active()) {
        Q3Demo_ClientBegin(ent);
        return;
    }

    // a Quake 1 level run by its progs: they make the player (g_q1vm_game.c)
    if (Q1VM_Active()) {
        Q1VM_ClientBegin(ent);
        return;
    }

    // The client cleared its inventory copy when it connected, and a loadgame
    // or hub return below takes the waiting body without PutClientInServer, so
    // reset here too. Otherwise G_SendInventory, still holding what it sent
    // before the load, sees nothing new and the weapon bar has no weapons until
    // a shot changes the ammo count.
    G_ResetInventoryTracking(ent);

    if (deathmatch->value) {
        ClientBeginDeathmatch(ent);
        return;
    }

    // if there is already a body waiting for us (a loadgame), just
    // take it, otherwise spawn one from scratch
    if (ent->inuse == true) {
        // the client has cleared the client side viewangles upon
        // connecting to the server, which is different than the
        // state when the game is saved, so we need to compensate
        // with deltaangles
        for (i = 0 ; i < 3 ; i++)
            ent->client->ps.pmove.delta_angles[i] = ANGLE2SHORT(ent->client->ps.viewangles[i]);

        // A hub return lands here too (SV_AutoSaveEnd saves the player's body
        // with the level), but the gclient came across from the level just
        // left, so ps.gunindex is that level's model index - here it can name
        // an inline brush model instead, and the view weapon vanishes.
        // Re-register it against this level's configstrings.
        if (ent->client->pers.weapon && ent->client->pers.weapon->view_model)
            ent->client->ps.gunindex = gi.modelindex(ent->client->pers.weapon->view_model);
    } else {
        // a spawn point will completely reinitialize the entity
        // except for the persistant data that was initialized at
        // ClientConnect() time
        G_InitEdict(ent);
        ent->classname = "player";
        InitClientResp(ent->client);
        PutClientInServer(ent);
    }

    if (level.intermission_framenum) {
        MoveClientToIntermission(ent);
    } else {
        // send effect if in a multiplayer game
        if (game.maxclients > 1) {
            gi.WriteByte(svc_muzzleflash);
            gi.WriteShort(ent - g_edicts);
            gi.WriteByte(MZ_LOGIN);
            gi.multicast(ent->s.origin, MULTICAST_PVS);

            gi.bprintf(PRINT_HIGH, "%s entered the game\n", ent->client->pers.netname);
        }
    }

    // make sure all view stuff is valid
    ClientEndServerFrame(ent);

    // [rerelease] this level's row of the end of unit screen; here so its
    // clock starts only once a player is actually in the level
    G_SetLevelEntry();
}

/*
===========
ClientUserInfoChanged

called whenever the player updates a userinfo variable.

The game can override any of the settings in place
(forcing skins or names, etc) before copying it off.
============
*/
void ClientUserinfoChanged(edict_t *ent, char *userinfo)
{
    char    *s;
    int     playernum;

    // check for malformed or illegal info strings
    if (!Info_Validate(userinfo)) {
        strcpy(userinfo, "\\name\\badinfo\\skin\\male/grunt");
    }

    // set name
    s = Info_ValueForKey(userinfo, "name");
    Q_strlcpy(ent->client->pers.netname, s, sizeof(ent->client->pers.netname));

    // set spectator
    s = Info_ValueForKey(userinfo, "spectator");
    // spectators are only supported in deathmatch
    if (deathmatch->value && *s && strcmp(s, "0"))
        ent->client->pers.spectator = true;
    else
        ent->client->pers.spectator = false;

    // set skin; in team play, the team's (the userinfo keeps theirs)
    s = (char *)Team_Skin(ent, Info_ValueForKey(userinfo, "skin"));

    playernum = ent - g_edicts - 1;

    // combine name and skin into a configstring - in a Quake III demo the
    // skins are its players' (g_q3demo.c: the recorded player's is slot 0)
    if (!Q3Demo_Active())
        gi.configstring(CS_PLAYERSKINS + playernum, va("%s\\%s", ent->client->pers.netname, s));

    // fov
    if (deathmatch->value && ((int)dmflags->value & DF_FIXED_FOV)) {
        ent->client->ps.fov = 90;
    } else {
        ent->client->ps.fov = atoi(Info_ValueForKey(userinfo, "fov"));
        if (ent->client->ps.fov < 1)
            ent->client->ps.fov = 90;
        else if (ent->client->ps.fov > 160)
            ent->client->ps.fov = 160;
    }

    // handedness
    s = Info_ValueForKey(userinfo, "hand");
    if (strlen(s)) {
        ent->client->pers.hand = atoi(s);
    }

    // save off the userinfo in case we want to check something later
    Q_strlcpy(ent->client->pers.userinfo, userinfo, sizeof(ent->client->pers.userinfo));
}


/*
===========
ClientConnect

Called when a player begins connecting to the server.
The game can refuse entrance to a client by returning false.
If the client is allowed, the connection process will continue
and eventually get to ClientBegin()
Changing levels will NOT cause this to be called again, but
loadgames will.
============
*/
qboolean ClientConnect(edict_t *ent, char *userinfo)
{
    char    *value;

    // check to see if they are on the banned IP list
    value = Info_ValueForKey(userinfo, "ip");
     if (SV_FilterPacket(value)) {
        Info_SetValueForKey(userinfo, "rejmsg", "Banned.");
        return false;
    }

    // check for a spectator
    value = Info_ValueForKey(userinfo, "spectator");
    if (deathmatch->value && *value && strcmp(value, "0")) {
        int i, numspec;

        if (*spectator_password->string &&
            strcmp(spectator_password->string, "none") &&
            strcmp(spectator_password->string, value)) {
            Info_SetValueForKey(userinfo, "rejmsg", "Spectator password required or incorrect.");
            return false;
        }

        // count spectators
        for (i = numspec = 0; i < maxclients->value; i++)
            if (g_edicts[i + 1].inuse && g_edicts[i + 1].client->pers.spectator)
                numspec++;

        if (numspec >= maxspectators->value) {
            Info_SetValueForKey(userinfo, "rejmsg", "Server spectator limit is full.");
            return false;
        }
    } else {
        // check for a password
        value = Info_ValueForKey(userinfo, "password");
        if (*password->string && strcmp(password->string, "none") &&
            strcmp(password->string, value)) {
            Info_SetValueForKey(userinfo, "rejmsg", "Password required or incorrect.");
            return false;
        }
    }


    // they can connect - into a bot's slot, if that is the one the server
    // gave them: the bot makes way
    Bot_ClientConnecting(ent);
    ent->client = game.clients + (ent - g_edicts - 1);

    // if there is already a body waiting for us (a loadgame), just
    // take it, otherwise spawn one from scratch
    if (ent->inuse == false) {
        // clear the respawning variables; a new connection starts teamless
        ent->client->resp.team = TEAM_NONE;
        InitClientResp(ent->client);
        if (!game.autosaved || !ent->client->pers.weapon)
            InitClientPersistant(ent->client);
    }

    ClientUserinfoChanged(ent, userinfo);

    if (game.maxclients > 1)
        gi.dprintf("%s connected\n", ent->client->pers.netname);

    ent->svflags = 0; // make sure we start with known default
    ent->client->pers.connected = true;
    return true;
}

/*
===========
ClientDisconnect

Called when a player drops from the server.
Will not be called between levels.
============
*/
void ClientDisconnect(edict_t *ent)
{
    //int     playernum;

    if (!ent->client)
        return;

    gi.bprintf(PRINT_HIGH, "%s disconnected\n", ent->client->pers.netname);

    if (Q1Demo_Active()) {
        Q1Demo_ClientDisconnect(ent);
        gi.configstring(CS_PLAYERSKINS + (int)(ent - g_edicts - 1), "");
        return;
    }

    // the player skins are the demo's players' (g_q3demo.c)
    if (Q3Demo_Active()) {
        Q3Demo_ClientDisconnect(ent);
        return;
    }

    if (Q1VM_Active()) {
        Q1VM_ClientDisconnect(ent);
        gi.configstring(CS_PLAYERSKINS + (int)(ent - g_edicts - 1), "");
        return;
    }

    // a flag or tech they held goes back in play
    CTF_PlayerLeft(ent);
    TA_PlayerLeft(ent);     // ... and Team Arena's persistent powerup

    // send effect
    if (ent->inuse) {
        gi.WriteByte(svc_muzzleflash);
        gi.WriteShort(ent - g_edicts);
        gi.WriteByte(MZ_LOGOUT);
        gi.multicast(ent->s.origin, MULTICAST_PVS);
    }

    gi.unlinkentity(ent);
    ent->s.modelindex = 0;
    ent->s.modelindex2 = 0;
    ent->s.sound = 0;
    ent->s.event = 0;
    ent->s.effects = 0;
    ent->s.renderfx = 0;
    ent->s.solid = 0;
    ent->solid = SOLID_NOT;
    ent->inuse = false;
    ent->classname = "disconnected";
    ent->client->pers.connected = false;

    // FIXME: don't break skins on corpses, etc
    //playernum = ent-g_edicts-1;
    //gi.configstring (CS_PLAYERSKINS+playernum, "");
}


//==============================================================


edict_t *pm_passent;

// pmove doesn't need to know about passent and contentmask
trace_t q_gameabi PM_trace(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end)
{
    if (pm_passent->health > 0)
        return gi.trace(start, mins, maxs, end, pm_passent, MASK_PLAYERSOLID);
    else
        return gi.trace(start, mins, maxs, end, pm_passent, MASK_DEADSOLID);
}

unsigned CheckBlock(void *b, int c)
{
    int v, i;
    v = 0;
    for (i = 0 ; i < c ; i++)
        v += ((byte *)b)[i];
    return v;
}
void PrintPmove(pmove_t *pm)
{
    unsigned    c1, c2;

    c1 = CheckBlock(&pm->s, sizeof(pm->s));
    c2 = CheckBlock(&pm->cmd, sizeof(pm->cmd));
    Com_Printf("sv %3i:%i %i\n", pm->cmd.impulse, c1, c2);
}

/*
==============
ClientThink

This will be called once for each client frame, which will
usually be a couple times for each server frame.
==============
*/
void ClientThink(edict_t *ent, usercmd_t *ucmd)
{
    gclient_t   *client;
    edict_t *other;
    int     i, j;
    pmove_t pm;

    level.current_entity = ent;
    client = ent->client;

    // a Quake III server joined: our move goes to it (g_q3demo.c LIVE)
    if (Q3Demo_Live()) {
        Q3Demo_ClientThink(ent, ucmd);
        return;
    }

    // a Quake 1 or Quake III demo: nothing to move (g_q1demo.c, g_q3demo.c)
    if (Q1Demo_Active() || Q3Demo_Active())
        return;

    // a Quake 1 level run by its progs (g_q1vm_game.c)
    if (Q1VM_Active()) {
        Q1VM_ClientThink(ent, ucmd);
        return;
    }

    if (level.intermission_framenum) {
        client->ps.pmove.pm_type = PM_FREEZE;
        // can exit intermission after five seconds.
        // [rerelease] the changemap test is what makes a target_camera safe: it
        // holds the clients frozen in "intermission" for the whole fly-through,
        // and changemap stays NULL until its killtarget finally runs
        // BeginIntermission. Without this a button press part-way through the
        // shot would call ExitLevel with nowhere to go.
        // The Quake III campaign waits for its postgame screen's buttons instead.
        if (level.changemap && !SP_Active()
            && level.framenum > level.intermission_framenum + 5.0f * BASE_FRAMERATE
            && (ucmd->buttons & BUTTON_ANY))
            level.exitintermission = true;
        return;
    }

    /* [rerelease] Quake II 64 has no crouching: on the q64/ maps pmove ignores
       the key (pmoveParams_t.n64, set by the engine for the rerelease game
       only - hence M_RereleaseGame). Say so rather than leave the key looking
       broken, the way KEX does: on the third frame it is held, then at most
       once every ten seconds, four times in all. Only on the ground; in water
       the same key still swims down. */
    if (level.is_n64 && M_RereleaseGame() && ucmd->upmove < 0 && ent->groundentity
        && client->n64_crouch_warn_times < 12
        && client->n64_crouch_warn_framenum <= level.framenum
        && (++client->n64_crouch_warn_times % 3) == 0) {
        char    msg[MAX_QPATH * 2];

        client->n64_crouch_warn_framenum = level.framenum + 10 * BASE_FRAMERATE;
        L10N_Format(msg, sizeof(msg), "$g_n64_crouching",
                    "Quake II 64 does not have crouching.", "");
        gi.centerprintf(ent, "%s", msg);
    }

    pm_passent = ent;

    // CTF: the hook pulls before the move
    CTF_ClientThink(ent);

    if (ent->client->chase_target) {

        client->resp.cmd_angles[0] = SHORT2ANGLE(ucmd->angles[0]);
        client->resp.cmd_angles[1] = SHORT2ANGLE(ucmd->angles[1]);
        client->resp.cmd_angles[2] = SHORT2ANGLE(ucmd->angles[2]);

    } else {

        // set up for pmove
        memset(&pm, 0, sizeof(pm));

        if (ent->movetype == MOVETYPE_NOCLIP)
            client->ps.pmove.pm_type = PM_SPECTATOR;
        else if (ent->s.modelindex != 255)
            client->ps.pmove.pm_type = PM_GIB;
        else if (ent->deadflag)
            client->ps.pmove.pm_type = PM_DEAD;
        else if (TA_Invulnerable(ent))
            client->ps.pmove.pm_type = PM_FREEZE;   // Team Arena's sphere holds you (PM_InvulnerabilityMove)
        else
            client->ps.pmove.pm_type = PM_NORMAL;

        // [rerelease] trigger_gravity scales a touching entity's gravity through
        // ent->gravity, but vanilla fed sv_gravity straight to pmove, so the
        // trigger only ever moved non-players. mguhub's gateway ring room is the
        // one shipped map that sets it (0.5), and without this the long floaty
        // jump under the ring is just a normal jump.
        client->ps.pmove.gravity = sv_gravity->value * ent->gravity;
        // Quake III: Haste and Flight travel in the gravity (g_q3.c)
        client->ps.pmove.gravity = Q3_PmoveGravity(ent, client->ps.pmove.gravity);
        pm.s = client->ps.pmove;

        for (i = 0 ; i < 3 ; i++) {
            // a velocity past the short's +-4095 a second wrapped round and
            // threw the player the other way (GitHub #36): held to it
            float v = ent->velocity[i];
            pm.s.origin[i] = COORD2SHORT(ent->s.origin[i]);
            pm.s.velocity[i] = COORD2SHORT(clamp(v, -4095.0f, 4095.0f));
        }

        if (memcmp(&client->old_pmove, &pm.s, sizeof(pm.s))) {
            pm.snapinitial = true;
            //      gi.dprintf ("pmove changed!\n");
        }

        pm.cmd = *ucmd;

        pm.trace = PM_trace;    // adds default parms
        pm.pointcontents = gi.pointcontents;

        // perform a pmove
        gi.Pmove(&pm);

        for (i = 0 ; i < 3 ; i++) {
            ent->s.origin[i] = SHORT2COORD(pm.s.origin[i]);
            ent->velocity[i] = SHORT2COORD(pm.s.velocity[i]);
        }

        VectorCopy(pm.mins, ent->mins);
        VectorCopy(pm.maxs, ent->maxs);

        client->resp.cmd_angles[0] = SHORT2ANGLE(ucmd->angles[0]);
        client->resp.cmd_angles[1] = SHORT2ANGLE(ucmd->angles[1]);
        client->resp.cmd_angles[2] = SHORT2ANGLE(ucmd->angles[2]);

        // play jump sound when pmove actually starts a jump (PMF_JUMP_HELD
        // newly set), rather than guessing from ground entity changes
        if (~client->ps.pmove.pm_flags & pm.s.pm_flags & PMF_JUMP_HELD && pm.waterlevel == 0) {
            gi.sound(ent, CHAN_VOICE, gi.soundindex("*jump1.wav"), 1, ATTN_NORM, 0);
            PlayerNoise(ent, ent->s.origin, PNOISE_SELF);
        }

        // save results of pmove
        client->ps.pmove = pm.s;
        client->old_pmove = pm.s;

        ent->viewheight = pm.viewheight;
        ent->waterlevel = pm.waterlevel;
        ent->watertype = pm.watertype;
        ent->groundentity = pm.groundentity;
        if (pm.groundentity)
            ent->groundentity_linkcount = pm.groundentity->linkcount;

        if (ent->deadflag) {
            client->ps.viewangles[ROLL] = 40;
            client->ps.viewangles[PITCH] = -15;
            client->ps.viewangles[YAW] = client->killer_yaw;
        } else {
            VectorCopy(pm.viewangles, client->v_angle);
            VectorCopy(pm.viewangles, client->ps.viewangles);
        }

        gi.linkentity(ent);

        // [rerelease] trigger_gravity re-applies itself from touch every frame,
        // so clear the multiplier first - otherwise the last value the player
        // walked through sticks for the rest of the level.
        ent->gravity = 1.0f;

        if (ent->movetype != MOVETYPE_NOCLIP)
            G_TouchTriggers(ent);

        // touch other objects
        for (i = 0 ; i < pm.numtouch ; i++) {
            other = pm.touchents[i];
            for (j = 0 ; j < i ; j++)
                if (pm.touchents[j] == other)
                    break;
            if (j != i)
                continue;   // duplicated
            if (!other->touch)
                continue;
            other->touch(other, ent, NULL, NULL);
        }

    }

    client->oldbuttons = client->buttons;
    client->buttons = ucmd->buttons;
    client->latched_buttons |= client->buttons & ~client->oldbuttons;

    // +use is Quake III's "use item" (+button2): the holdable, once a press
    // (g_q3.c; nothing happens without one). Quake II's game never read it.
    if ((client->buttons & BUTTON_USE) && !(client->oldbuttons & BUTTON_USE))
        Q3_UseHoldable(ent);

    // save light level the player is standing on for
    // monster sighting AI
    ent->light_level = ucmd->lightlevel;

    // Quake III's guns run on every command, from the final position
    // (g_q3weap.c): their fire rates are finer than the 10 Hz frame
    if (!client->resp.spectator)
        Q3W_Think(ent, ucmd);

    // fire weapon from final position if needed
    if (client->latched_buttons & BUTTON_ATTACK) {
        if (client->resp.spectator) {

            client->latched_buttons = 0;

            if (client->chase_target) {
                client->chase_target = NULL;
                client->ps.pmove.pm_flags &= ~PMF_NO_PREDICTION;
            } else
                GetChaseTarget(ent);

        } else if (!client->weapon_thunk) {
            client->weapon_thunk = true;
            Think_Weapon(ent);
        }
    }

    if (client->resp.spectator) {
        if (ucmd->upmove >= 10) {
            if (!(client->ps.pmove.pm_flags & PMF_JUMP_HELD)) {
                client->ps.pmove.pm_flags |= PMF_JUMP_HELD;
                if (client->chase_target)
                    ChaseNext(ent);
                else
                    GetChaseTarget(ent);
            }
        } else
            client->ps.pmove.pm_flags &= ~PMF_JUMP_HELD;
    }

    // update chase cam if being followed
    for (i = 1; i <= maxclients->value; i++) {
        other = g_edicts + i;
        if (other->inuse && other->client->chase_target == ent)
            UpdateChaseCam(other);
    }
}


/*
==============
ClientBeginServerFrame

This will be called once for each server frame, before running
any other entities in the world.
==============
*/
void ClientBeginServerFrame(edict_t *ent)
{
    gclient_t   *client;
    int         buttonMask;

    if (level.intermission_framenum)
        return;

    client = ent->client;

    if (deathmatch->value &&
        client->pers.spectator != client->resp.spectator &&
        (level.framenum - client->respawn_framenum) >= 5 * BASE_FRAMERATE) {
        spectator_respawn(ent);
        return;
    }

    // run weapon animations if it hasn't been done by a ucmd_t
    if (!client->weapon_thunk && !client->resp.spectator)
        Think_Weapon(ent);
    else
        client->weapon_thunk = false;

    if (ent->deadflag) {
        // wait for any button just going down
        if (level.framenum > client->respawn_framenum) {
            // in deathmatch, only wait for attack button
            if (deathmatch->value)
                buttonMask = BUTTON_ATTACK;
            else
                buttonMask = -1;

            if ((client->latched_buttons & buttonMask) ||
                (deathmatch->value && ((int)dmflags->value & DF_FORCE_RESPAWN))) {
                respawn(ent);
                client->latched_buttons = 0;
            }
        }
        return;
    }

    // add player trail so monsters can follow
    if (!deathmatch->value)
        if (!visible(ent, PlayerTrail_LastSpot()))
            PlayerTrail_Add(ent->s.old_origin);

    client->latched_buttons = 0;
}
