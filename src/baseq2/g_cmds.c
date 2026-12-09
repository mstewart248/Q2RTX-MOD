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
#include "m_player.h"


char *ClientTeam(edict_t *ent)
{
    char        *p;
    static char value[512];

    value[0] = 0;

    if (!ent->client)
        return value;

    strcpy(value, Info_ValueForKey(ent->client->pers.userinfo, "skin"));
    p = strchr(value, '/');
    if (!p)
        return value;

    if ((int)(dmflags->value) & DF_MODELTEAMS) {
        *p = 0;
        return value;
    }

    // if ((int)(dmflags->value) & DF_SKINTEAMS)
    return ++p;
}

bool OnSameTeam(edict_t *ent1, edict_t *ent2)
{
    char    ent1Team [512];
    char    ent2Team [512];

    // a co-op bot match: every player on one side, so friendly fire is the
    // menu's (Team_NoFriendlyFire) - as the rerelease's coop has it
    if (G_BotCoop())
        return ent1->client && ent2->client && ent1 != ent2;

    // team deathmatch: red and blue (g_bot.c)
    if (G_TeamPlay()) {
        if (!ent1->client || !ent2->client)
            return false;
        return ent1->client->resp.team != TEAM_NONE &&
               ent1->client->resp.team == ent2->client->resp.team;
    }

    if (!((int)(dmflags->value) & (DF_MODELTEAMS | DF_SKINTEAMS)))
        return false;

    strcpy(ent1Team, ClientTeam(ent1));
    strcpy(ent2Team, ClientTeam(ent2));

    if (strcmp(ent1Team, ent2Team) == 0)
        return true;
    return false;
}


// `menu` is false when the game itself reselects, so a chasing spectator's
// target only changes on an invnext/invprev the player pressed.
void SelectNextItem(edict_t *ent, int itflags, bool menu)
{
    gclient_t   *cl;
    int         i, index;
    gitem_t     *it;

    cl = ent->client;

    if (menu && cl->chase_target) {
        ChaseNext(ent);
        return;
    }

    // scan  for the next valid one
    for (i = 1 ; i <= MAX_ITEMS ; i++) {
        index = (cl->pers.selected_item + i) % MAX_ITEMS;
        if (!cl->pers.inventory[index])
            continue;
        it = &itemlist[index];
        if (!it->use)
            continue;
        if (!(it->flags & itflags))
            continue;

        cl->pers.selected_item = index;
        return;
    }

    cl->pers.selected_item = -1;
}

void SelectPrevItem(edict_t *ent, int itflags)
{
    gclient_t   *cl;
    int         i, index;
    gitem_t     *it;

    cl = ent->client;

    if (cl->chase_target) {
        ChasePrev(ent);
        return;
    }

    // scan  for the next valid one
    for (i = 1 ; i <= MAX_ITEMS ; i++) {
        index = (cl->pers.selected_item + MAX_ITEMS - i) % MAX_ITEMS;
        if (!cl->pers.inventory[index])
            continue;
        it = &itemlist[index];
        if (!it->use)
            continue;
        if (!(it->flags & itflags))
            continue;

        cl->pers.selected_item = index;
        return;
    }

    cl->pers.selected_item = -1;
}

void ValidateSelectedItem(edict_t *ent)
{
    gclient_t   *cl;

    cl = ent->client;

    if (cl->pers.inventory[cl->pers.selected_item])
        return;     // valid

    // [Update 1] an emptied slot no longer cycles the chase camera
    SelectNextItem(ent, -1, !M_RereleaseGame());
}


//=================================================================================

/*
==================
Cmd_Give_f

Give items to a client
==================
*/
void Cmd_Give_f(edict_t *ent)
{
    char        *name;
    gitem_t     *it;
    int         index;
    int         i;
    bool        give_all;
    edict_t     *it_ent;

    if ((deathmatch->value || coop->value) && !sv_cheats->value) {
        gi.cprintf(ent, PRINT_HIGH, "You must run the server with '+set cheats 1' to enable this command.\n");
        return;
    }

    name = gi.args();

    if (Q_stricmp(name, "all") == 0)
        give_all = true;
    else
        give_all = false;

    // "give unlimited": everything "give all" gives, plus ammo that never
    // runs out (FL_UNLIMITED_AMMO, refilled every frame by
    // G_RefillUnlimitedAmmo). It toggles like god mode; "give unlimited 1"
    // or "give unlimited 0" sets it outright. Turning it off keeps whatever
    // is in the inventory.
    if (Q_stricmp(gi.argv(1), "unlimited") == 0) {
        bool on;

        if (gi.argc() >= 3)
            on = atoi(gi.argv(2)) != 0;
        else
            on = !(ent->flags & FL_UNLIMITED_AMMO);

        if (!on) {
            ent->flags &= ~FL_UNLIMITED_AMMO;
            gi.cprintf(ent, PRINT_HIGH, "unlimited ammo OFF\n");
            return;
        }

        ent->flags |= FL_UNLIMITED_AMMO;
        gi.cprintf(ent, PRINT_HIGH, "unlimited ammo ON\n");
        give_all = true;
    }

    if (give_all || Q_stricmp(gi.argv(1), "health") == 0) {
        if (!give_all && gi.argc() == 3)    // not "give unlimited 1"'s 1
            ent->health = atoi(gi.argv(2));
        else
            ent->health = ent->max_health;
        if (!give_all)
            return;
    }

    if (give_all || Q_stricmp(name, "weapons") == 0) {
        for (i = 0 ; i < game.num_items ; i++) {
            it = itemlist + i;
            if (!it->pickup)
                continue;
            if (!(it->flags & IT_WEAPON))
                continue;
            // Quake III's guns only in a game with them, and only to a
            // player who plays with them (g_q3weap.c)
            if (!!(it->flags & IT_Q3) != Q3W_PlayerQ3(ent))
                continue;
            // Team Arena's three only with its data (Q3W_Guns)
            if ((it->flags & IT_Q3) && it->tag >= Q3W_FIRST_TA && it->tag >= Q3W_Guns())
                continue;
            // and Quake's only to a player who plays with them, and then
            // only Quake's (g_q1weap.c): the rest are what they stand in for
            if (!!(it->flags & IT_Q1) != Q1W_PlayerQ1(ent))
                continue;
            ent->client->pers.inventory[i] += 1;
            // Load it now, as a map's own weapons are. Otherwise each gun's
            // view model was registered on its first switch, its projectile
            // and sounds on its first shot, each one a disk load that hitched
            // the frame - what a give all weapon test measured (Matt, 11-09).
            PrecacheItem(it);
        }
        if (!give_all)
            return;
    }

    if (give_all || Q_stricmp(name, "ammo") == 0) {
        for (i = 0 ; i < game.num_items ; i++) {
            it = itemlist + i;
            if (!it->pickup)
                continue;
            if (!(it->flags & IT_AMMO))
                continue;
            if ((it->flags & IT_Q3) && !Q3W_PlayerQ3(ent))
                continue;
            Add_Ammo(ent, it, 1000);
            PrecacheItem(it);   // grenades, traps, tesla, prox are used as weapons
        }
        if (!give_all)
            return;
    }

    if (give_all || Q_stricmp(name, "armor") == 0) {
        gitem_armor_t   *info;

        it = FindItem("Jacket Armor");
        ent->client->pers.inventory[ITEM_INDEX(it)] = 0;

        it = FindItem("Combat Armor");
        ent->client->pers.inventory[ITEM_INDEX(it)] = 0;

        it = FindItem("Body Armor");
        info = (gitem_armor_t *)it->info;
        ent->client->pers.inventory[ITEM_INDEX(it)] = info->max_count;

        if (!give_all)
            return;
    }

    if (give_all || Q_stricmp(name, "Power Shield") == 0) {
        it = FindItem("Power Shield");
        it_ent = G_Spawn();
        it_ent->classname = it->classname;
        SpawnItem(it_ent, it);
        Touch_Item(it_ent, ent, NULL, NULL);
        if (it_ent->inuse)
            G_FreeEdict(it_ent);

        if (!give_all)
            return;
    }

    if (give_all) {
        for (i = 0 ; i < game.num_items ; i++) {
            it = itemlist + i;
            if (!it->pickup)
                continue;
            if (it->flags & (IT_ARMOR | IT_WEAPON | IT_AMMO | IT_CTF))
                continue;
            ent->client->pers.inventory[i] = 1;
        }
        return;
    }

    it = Q3W_FindItem(ent, name);
    if (!it) {
        name = gi.argv(1);
        it = Q3W_FindItem(ent, name);
        if (!it) {
            gi.cprintf(ent, PRINT_HIGH, "unknown item\n");
            return;
        }
    }

    if (!it->pickup) {
        gi.cprintf(ent, PRINT_HIGH, "non-pickup item\n");
        return;
    }

    index = ITEM_INDEX(it);

    if (it->flags & IT_AMMO) {
        if (gi.argc() == 3)
            ent->client->pers.inventory[index] = atoi(gi.argv(2));
        else
            ent->client->pers.inventory[index] += it->quantity;
        PrecacheItem(it);   // the other branch does it through SpawnItem
    } else {
        it_ent = G_Spawn();
        it_ent->classname = it->classname;
        SpawnItem(it_ent, it);
        Touch_Item(it_ent, ent, NULL, NULL);
        if (it_ent->inuse)
            G_FreeEdict(it_ent);
    }
}


/*
==================
Cmd_God_f

Sets client to godmode

argv(0) god
==================
*/
void Cmd_God_f(edict_t *ent)
{
    if ((deathmatch->value || coop->value) && !sv_cheats->value) {
        gi.cprintf(ent, PRINT_HIGH, "You must run the server with '+set cheats 1' to enable this command.\n");
        return;
    }

    ent->flags ^= FL_GODMODE;
    if (!(ent->flags & FL_GODMODE))
        gi.cprintf(ent, PRINT_HIGH, "godmode OFF\n");
    else
        gi.cprintf(ent, PRINT_HIGH, "godmode ON\n");
}


/*
==================
Cmd_Notarget_f

Sets client to notarget

argv(0) notarget
==================
*/
void Cmd_Notarget_f(edict_t *ent)
{
    if ((deathmatch->value || coop->value) && !sv_cheats->value) {
        gi.cprintf(ent, PRINT_HIGH, "You must run the server with '+set cheats 1' to enable this command.\n");
        return;
    }

    ent->flags ^= FL_NOTARGET;
    if (!(ent->flags & FL_NOTARGET))
        gi.cprintf(ent, PRINT_HIGH, "notarget OFF\n");
    else
        gi.cprintf(ent, PRINT_HIGH, "notarget ON\n");
}


/*
==================
Cmd_Noclip_f

argv(0) noclip
==================
*/
void Cmd_Noclip_f(edict_t *ent)
{
    if ((deathmatch->value || coop->value) && !sv_cheats->value) {
        gi.cprintf(ent, PRINT_HIGH, "You must run the server with '+set cheats 1' to enable this command.\n");
        return;
    }

    if (ent->movetype == MOVETYPE_NOCLIP) {
        ent->movetype = MOVETYPE_WALK;
        gi.cprintf(ent, PRINT_HIGH, "noclip OFF\n");
    } else {
        ent->movetype = MOVETYPE_NOCLIP;
        gi.cprintf(ent, PRINT_HIGH, "noclip ON\n");
    }
}


/*
==================
Cmd_SetPos_f

argv(0) setpos, argv(1..3) x y z, argv(4..5) OPTIONAL pitch yaw

Testing aid, same family as spawnmonster: drop the player at a named spot so a
specific piece of level geometry can be reached without playing up to it.

The optional angles matter for scripted verification: without them a screenshot
taken after a setpos faces whatever direction the player happened to be facing,
which is not reproducible between runs. Pitch is the usual Quake convention -
POSITIVE looks DOWN.
==================
*/
void Cmd_SetPos_f(edict_t *ent)
{
    vec3_t  origin, angles;
    bool    set_angles;
    int     i;

    if ((deathmatch->value || coop->value) && !sv_cheats->value) {
        gi.cprintf(ent, PRINT_HIGH, "You must run the server with '+set cheats 1' to enable this command.\n");
        return;
    }

    if (gi.argc() < 4) {
        gi.cprintf(ent, PRINT_HIGH, "usage: setpos <x> <y> <z> [pitch yaw]\n");
        return;
    }

    for (i = 0; i < 3; i++)
        origin[i] = atof(gi.argv(i + 1));

    set_angles = gi.argc() >= 6;
    VectorClear(angles);
    if (set_angles) {
        angles[PITCH] = atof(gi.argv(4));
        angles[YAW] = atof(gi.argv(5));
    }

    VectorCopy(origin, ent->s.origin);
    VectorClear(ent->velocity);
    ent->s.origin[2] += 1;

    // stop the client predicting its way back to where it was
    ent->client->ps.pmove.origin[0] = origin[0] * 8;
    ent->client->ps.pmove.origin[1] = origin[1] * 8;
    ent->client->ps.pmove.origin[2] = origin[2] * 8;
    ent->client->ps.pmove.pm_flags |= PMF_TIME_TELEPORT;
    ent->client->ps.pmove.pm_time = 14;

    if (set_angles) {
        // delta_angles is what the client adds to its own mouse input, so this
        // is the only way to aim a client from the game side; PMF_TIME_TELEPORT
        // above is what stops it snapping straight back.
        for (i = 0; i < 3; i++)
            ent->client->ps.pmove.delta_angles[i] =
                ANGLE2SHORT(angles[i] - ent->client->resp.cmd_angles[i]);

        VectorCopy(angles, ent->s.angles);
        VectorCopy(angles, ent->client->ps.viewangles);
        VectorCopy(angles, ent->client->v_angle);
    }

    gi.linkentity(ent);

    if (set_angles)
        gi.cprintf(ent, PRINT_HIGH, "setpos %.0f %.0f %.0f pitch %.0f yaw %.0f\n",
                   origin[0], origin[1], origin[2], angles[PITCH], angles[YAW]);
    else
        gi.cprintf(ent, PRINT_HIGH, "setpos %.0f %.0f %.0f\n", origin[0], origin[1], origin[2]);
}


/*
==================
Cmd_SpawnMonster_f

argv(0) spawnmonster, argv(1) classname

Drops a monster in front of the player. Every boss in the rerelease maps sits
behind a level's worth of map, which makes "does this port actually work"
impossible to answer without playing to it; this answers it in one line. Cheat
gated exactly like noclip.
==================
*/
/*
=================
Cmd_FireTarget_f

firetarget <targetname> - fires everything with that targetname, exactly as a
trigger would. The MGU maps drive most of their scripted entities from triggers
the player has to walk into, which makes them awkward to verify; this pokes one
directly from wherever you are standing.

The player is passed as both `other` and `activator`, which is what a
trigger_multiple does, so entities that read either see what they expect.
=================
*/
void Cmd_FireTarget_f(edict_t *ent)
{
    const char  *name;
    edict_t     *t;
    int         count = 0;

    if ((deathmatch->value || coop->value) && !sv_cheats->value) {
        gi.cprintf(ent, PRINT_HIGH, "You must run the server with '+set cheats 1' to enable this command.\n");
        return;
    }

    name = gi.argv(1);
    if (!name || !*name) {
        gi.cprintf(ent, PRINT_HIGH, "usage: firetarget <targetname>\n");
        return;
    }

    t = NULL;
    while ((t = G_Find(t, FOFS(targetname), (char *)name))) {
        if (!t->use)
            continue;
        t->use(t, ent, ent);
        count++;
        // t->use can free the entity, so G_Find must resume from a live one
        if (!t->inuse)
            break;
    }

    gi.cprintf(ent, PRINT_HIGH, "fired %d entit%s named %s\n",
               count, count == 1 ? "y" : "ies", name);
}

/*
=================
Cmd_WhatIsIt_f

whatisit [radius] - names the entity you are looking at, and prints the three
fields that decide how it is DRAWN and how it FIGHTS: s.modelindex, s.skinnum
and style.

Why those three. A monster's appearance and its weapon come from different
places, and when they disagree a screenshot cannot tell you which half is
wrong. The soldier family is the worst case: models/monsters/soldier and
models/monsters/soldierh are the same 434 triangles with different artwork, the
six skins of each sit at the same indices, and soldier_fire picks the weapon
from style + skinnum rather than from the model. So "a light soldier firing a
lasergun beam" has three unrelated explanations - the wrong model, the wrong
skin index, or a stale style - and this says which in one line.

Aim-assisted like the player's own auto-aim: a straight trace first, then the
nearest monster within a cone, so a monster that is slightly off-crosshair
still answers. Cheat gated exactly like spawnmonster.
=================
*/
void Cmd_WhatIsIt_f(edict_t *ent)
{
    vec3_t      forward, start, end, dir;
    trace_t     tr;
    edict_t     *t, *best = NULL;
    float       radius, bestdot = 0.90f;

    if ((deathmatch->value || coop->value) && !sv_cheats->value) {
        gi.cprintf(ent, PRINT_HIGH, "You must run the server with '+set cheats 1' to enable this command.\n");
        return;
    }

    radius = (gi.argc() > 1) ? atof(gi.argv(1)) : 2048.0f;
    if (radius <= 0)
        radius = 2048.0f;

    AngleVectors(ent->client->v_angle, forward, NULL, NULL);
    VectorCopy(ent->s.origin, start);
    start[2] += ent->viewheight;
    VectorMA(start, radius, forward, end);

    tr = gi.trace(start, NULL, NULL, end, ent, MASK_SHOT);
    if (tr.ent && tr.ent->inuse && tr.ent != world)
        best = tr.ent;

    // nothing under the crosshair - take the monster closest to the aim
    if (!best) {
        t = NULL;
        while ((t = findradius(t, ent->s.origin, radius))) {
            if (!(t->svflags & SVF_MONSTER) || !t->inuse)
                continue;
            VectorSubtract(t->s.origin, start, dir);
            VectorNormalize(dir);
            if (DotProduct(dir, forward) > bestdot) {
                bestdot = DotProduct(dir, forward);
                best = t;
            }
        }
    }

    if (!best) {
        gi.cprintf(ent, PRINT_HIGH, "whatisit: nothing within %.0f units\n", radius);
        return;
    }

    gi.cprintf(ent, PRINT_HIGH,
               "%s #%d: modelindex %d, skinnum %d, style %d, health %d/%d, spawnflags %d\n",
               best->classname ? best->classname : "(no classname)",
               (int)(best - g_edicts), best->s.modelindex, best->s.skinnum,
               best->style, best->health, best->max_health, best->spawnflags);
}

/*
=================
Cmd_KillMonsters_f

killmonsters [radius] - kills every live monster within radius (default 1024) by
dealing lethal damage, so the whole death path runs: T_Damage ->
monster_death_use -> the item drop, deathtarget, healthtarget and killtarget.

Same family as spawnmonster/setpos/firetarget. It exists because that path is
otherwise hard to reach on purpose: several of these monsters stand behind a
level's worth of geometry, and shooting one from a scripted cfg is unreliable -
a monster standing point blank but off-crosshair eats every railgun shot, and a
walking one leaves the room before the script fires. That cost several
verification runs on rhangar1's gladiator, which is the only monster in the
shipped maps that pairs "item" with "itemtarget".

Damage is MOD_TELEFRAG with DAMAGE_NO_PROTECTION so power armor, a shield or the
monster's own resistances cannot absorb it.
=================
*/
void Cmd_KillMonsters_f(edict_t *ent)
{
    edict_t *t = NULL;
    float   radius;
    int     count = 0;

    if ((deathmatch->value || coop->value) && !sv_cheats->value) {
        gi.cprintf(ent, PRINT_HIGH, "You must run the server with '+set cheats 1' to enable this command.\n");
        return;
    }

    radius = (gi.argc() > 1) ? atof(gi.argv(1)) : 1024.0f;
    if (radius <= 0)
        radius = 1024.0f;

    while ((t = findradius(t, ent->s.origin, radius))) {
        if (!(t->svflags & SVF_MONSTER))
            continue;
        if (t->health <= 0 || t->deadflag == DEAD_DEAD)
            continue;

        T_Damage(t, ent, ent, vec3_origin, t->s.origin, vec3_origin,
                 t->health + t->max_health, 0, DAMAGE_NO_PROTECTION, MOD_TELEFRAG);
        count++;

        // T_Damage can free the entity, and findradius walks the edict array
        // from the one it is handed, so it has to resume from a live entity
        if (!t->inuse)
            break;
    }

    gi.cprintf(ent, PRINT_HIGH, "killed %d monster%s within %.0f units\n",
               count, count == 1 ? "" : "s", radius);
}

void Cmd_SpawnMonster_f(edict_t *ent)
{
    vec3_t      forward, spot;
    trace_t     tr;
    edict_t     *monster;
    const char  *classname;
    float       dist;

    if ((deathmatch->value || coop->value) && !sv_cheats->value) {
        gi.cprintf(ent, PRINT_HIGH, "You must run the server with '+set cheats 1' to enable this command.\n");
        return;
    }

    classname = gi.argv(1);
    if (!classname || !*classname || strncmp(classname, "monster_", 8)) {
        gi.cprintf(ent, PRINT_HIGH, "usage: spawnmonster <monster_classname> [distance]\n");
        return;
    }

    // Optional distance.  The default 256 is close enough that several
    // rerelease behaviours can never trigger from a spawned monster - the
    // infantry run-and-gun needs 330+ - which makes them untestable without
    // walking to a real one.
    dist = 256.0f;
    if (gi.argc() > 2) {
        dist = atof(gi.argv(2));
        if (dist < 64.0f)
            dist = 64.0f;
        else if (dist > 2000.0f)
            dist = 2000.0f;
    }

    AngleVectors(ent->client->v_angle, forward, NULL, NULL);
    forward[2] = 0;
    VectorNormalize(forward);
    VectorMA(ent->s.origin, dist, forward, spot);

    // do not drop one inside a wall
    tr = gi.trace(ent->s.origin, NULL, NULL, spot, ent, MASK_SOLID);
    VectorCopy(tr.endpos, spot);
    VectorMA(spot, -32, forward, spot);

    monster = G_Spawn();
    VectorCopy(spot, monster->s.origin);
    VectorCopy(ent->s.angles, monster->s.angles);
    monster->s.angles[PITCH] = monster->s.angles[ROLL] = 0;
    monster->s.angles[YAW] += 180;
    monster->classname = ED_NewString(classname);

    ED_CallSpawn(monster);

    // ED_CallSpawn does NOT free the edict when the classname has no spawn
    // function - it only prints - so `inuse` is still set on a name that does
    // not exist. Testing for a real monster is what actually catches that:
    // FoundTarget below reaches monsterinfo.run, which is NULL on an entity
    // that never spawned, and a typo'd classname took the whole game down.
    //
    // `run` alone is too strict: monster_tank_stand is a set-piece with no AI
    // at all - no run, no attacks, just a think that cycles its idle frames -
    // so it is a real spawn that this test would otherwise reject. A typo'd
    // classname sets NEITHER, which is what keeps the check honest.
    if (!monster->inuse || (!monster->monsterinfo.run && !monster->think)) {
        gi.cprintf(ent, PRINT_HIGH, "%s did not spawn\n", classname);
        if (monster->inuse)
            G_FreeEdict(monster);
        return;
    }

    // walkmonster_start/flymonster_start defer the real setup by a frame, and
    // monster_start_go then puts the monster in its stand move and clears what
    // we are about to set. Run it now instead, the same way CarrierSpawn does
    // for the flyers it launches.
    if (monster->think) {
        monster->nextthink = level.framenum;
        monster->think(monster);
    }

    if (!monster->inuse) {
        gi.cprintf(ent, PRINT_HIGH, "%s did not survive its start\n", classname);
        return;
    }

    // it has to be told about us or it just stands there.  An AI-less
    // set-piece (monster_tank_stand) has no run to hand the enemy to, and
    // FoundTarget would dereference it.
    if (monster->monsterinfo.run) {
        monster->enemy = ent;
        FoundTarget(monster);
    }

    gi.cprintf(ent, PRINT_HIGH, "spawned %s at %s\n", classname, vtos(spot));
}


/*
==================
Cmd_Use_f

Use an inventory item
==================
*/
void Cmd_Use_f(edict_t *ent)
{
    int         index;
    gitem_t     *it;
    char        *s;

    s = gi.args();
    it = Q3W_FindItem(ent, s);     // the player's own game's gun (g_q3weap.c)
    if (!it) {
        gi.cprintf(ent, PRINT_HIGH, "unknown item: %s\n", s);
        return;
    }
    if (!it->use) {
        gi.cprintf(ent, PRINT_HIGH, "Item is not usable.\n");
        return;
    }
    index = ITEM_INDEX(it);
    if (!ent->client->pers.inventory[index]) {
        gi.cprintf(ent, PRINT_HIGH, "Out of item: %s\n", s);
        return;
    }

    it->use(ent, it);
}


/*
==================
Cmd_Drop_f

Drop an inventory item
==================
*/
void Cmd_Drop_f(edict_t *ent)
{
    int         index;
    gitem_t     *it;
    char        *s;

    s = gi.args();
    it = Q3W_FindItem(ent, s);     // the player's own game's gun (g_q3weap.c)
    if (!it) {
        gi.cprintf(ent, PRINT_HIGH, "unknown item: %s\n", s);
        return;
    }
    if (!it->drop) {
        gi.cprintf(ent, PRINT_HIGH, "Item is not dropable.\n");
        return;
    }
    index = ITEM_INDEX(it);
    if (!ent->client->pers.inventory[index]) {
        gi.cprintf(ent, PRINT_HIGH, "Out of item: %s\n", s);
        return;
    }

    it->drop(ent, it);
}


/*
=================
Cmd_Inven_f
=================
*/
void Cmd_Inven_f(edict_t *ent)
{
    int         i;
    gclient_t   *cl;

    cl = ent->client;

    cl->showscores = false;
    cl->showhelp = false;

    if (cl->showinventory) {
        cl->showinventory = false;
        return;
    }

    cl->showinventory = true;

    gi.WriteByte(svc_inventory);
    for (i = 0 ; i < MAX_ITEMS ; i++) {
        gi.WriteShort(cl->pers.inventory[i]);
    }
    gi.unicast(ent, true);
}

/*
=================
Cmd_InvUse_f
=================
*/
void Cmd_InvUse_f(edict_t *ent)
{
    gitem_t     *it;

    ValidateSelectedItem(ent);

    if (ent->client->pers.selected_item == -1) {
        gi.cprintf(ent, PRINT_HIGH, "No item to use.\n");
        return;
    }

    it = &itemlist[ent->client->pers.selected_item];
    if (!it->use) {
        gi.cprintf(ent, PRINT_HIGH, "Item is not usable.\n");
        return;
    }
    it->use(ent, it);
}

/*
=================
G_CycleWeapon

Step dir places along the weapon order built by InitWeaponCycle() and raise the
first gun we are actually carrying.

Two things differ from the 1997 cycle.  The order is the rerelease's rather
than this tree's itemlist order, and weapnext runs FORWARD along it - the
original walks the item list backwards for weapnext, so "next" moves toward the
blaster.  Both are rerelease behaviour, so both are gated on M_RereleaseGame().

Returns false only when there is no cycle to walk, which leaves the caller on
the original scan.
=================
*/
static bool G_CycleWeapon(edict_t *ent, int dir)
{
    gclient_t   *cl = ent->client;
    int         i, pos, index;
    gitem_t     *it;

    if (!weapon_cycle_count || !cl->pers.weapon)
        return false;

    pos = weapon_cycle_pos[ITEM_INDEX(cl->pers.weapon)];
    if (pos < 0)
        return false;

    for (i = 1; i <= weapon_cycle_count; i++) {
        int next = ((pos + dir * i) % weapon_cycle_count + weapon_cycle_count) % weapon_cycle_count;

        index = weapon_cycle[next];
        if (!cl->pers.inventory[index])
            continue;
        it = &itemlist[index];
        if (!it->use)
            continue;
        it->use(ent, it);
        if (cl->pers.weapon == it || cl->newweapon == it)
            break;
    }

    return true;
}

/*
=================
Cmd_WeapPrev_f
=================
*/
void Cmd_WeapPrev_f(edict_t *ent)
{
    gclient_t   *cl;
    int         i, index;
    gitem_t     *it;
    int         selected_weapon;

    cl = ent->client;

    if (!cl->pers.weapon)
        return;

    if (M_RereleaseGame() && G_CycleWeapon(ent, -1))
        return;

    selected_weapon = ITEM_INDEX(cl->pers.weapon);

    // scan  for the next valid one
    for (i = 1 ; i <= MAX_ITEMS ; i++) {
        index = (selected_weapon + i) % MAX_ITEMS;
        if (!cl->pers.inventory[index])
            continue;
        it = &itemlist[index];
        if (!it->use)
            continue;
        if (!(it->flags & IT_WEAPON))
            continue;
        it->use(ent, it);
        if (cl->pers.weapon == it)
            return; // successful
    }
}

/*
=================
Cmd_WeapNext_f
=================
*/
void Cmd_WeapNext_f(edict_t *ent)
{
    gclient_t   *cl;
    int         i, index;
    gitem_t     *it;
    int         selected_weapon;

    cl = ent->client;

    if (!cl->pers.weapon)
        return;

    if (M_RereleaseGame() && G_CycleWeapon(ent, 1))
        return;

    selected_weapon = ITEM_INDEX(cl->pers.weapon);

    // scan  for the next valid one
    for (i = 1 ; i <= MAX_ITEMS ; i++) {
        index = (selected_weapon + MAX_ITEMS - i) % MAX_ITEMS;
        if (!cl->pers.inventory[index])
            continue;
        it = &itemlist[index];
        if (!it->use)
            continue;
        if (!(it->flags & IT_WEAPON))
            continue;
        it->use(ent, it);
        if (cl->pers.weapon == it)
            return; // successful
    }
}

/*
=================
Cmd_WeapLast_f
=================
*/
void Cmd_WeapLast_f(edict_t *ent)
{
    gclient_t   *cl;
    int         index;
    gitem_t     *it;

    cl = ent->client;

    if (!cl->pers.weapon || !cl->pers.lastweapon)
        return;

    index = ITEM_INDEX(cl->pers.lastweapon);
    if (!cl->pers.inventory[index])
        return;
    it = &itemlist[index];
    if (!it->use)
        return;
    if (!(it->flags & IT_WEAPON))
        return;
    it->use(ent, it);
}

/*
=================
Cmd_InvDrop_f
=================
*/
void Cmd_InvDrop_f(edict_t *ent)
{
    gitem_t     *it;

    ValidateSelectedItem(ent);

    if (ent->client->pers.selected_item == -1) {
        gi.cprintf(ent, PRINT_HIGH, "No item to drop.\n");
        return;
    }

    it = &itemlist[ent->client->pers.selected_item];
    if (!it->drop) {
        gi.cprintf(ent, PRINT_HIGH, "Item is not dropable.\n");
        return;
    }
    it->drop(ent, it);
}

/*
=================
Cmd_Kill_f
=================
*/
void Cmd_Kill_f(edict_t *ent)
{
    if ((level.framenum - ent->client->respawn_framenum) < 5 * BASE_FRAMERATE)
        return;
    ent->flags &= ~FL_GODMODE;
    ent->health = 0;
    meansOfDeath = MOD_SUICIDE;
    player_die(ent, ent, ent, 100000, ent->s.origin);
}

/*
=================
Cmd_PutAway_f
=================
*/
void Cmd_PutAway_f(edict_t *ent)
{
    ent->client->showscores = false;
    ent->client->showhelp = false;
    ent->client->showinventory = false;
}


int PlayerSort(void const *a, void const *b)
{
    int     anum, bnum;

    anum = *(int *)a;
    bnum = *(int *)b;

    anum = game.clients[anum].ps.stats[STAT_FRAGS];
    bnum = game.clients[bnum].ps.stats[STAT_FRAGS];

    if (anum < bnum)
        return -1;
    if (anum > bnum)
        return 1;
    return 0;
}

/*
=================
Cmd_Players_f
=================
*/
void Cmd_Players_f(edict_t *ent)
{
    int     i;
    int     count;
    char    small[64];
    char    large[1280];
    int     index[256];

    count = 0;
    for (i = 0 ; i < maxclients->value ; i++)
        if (game.clients[i].pers.connected) {
            index[count] = i;
            count++;
        }

    // sort by frags
    qsort(index, count, sizeof(index[0]), PlayerSort);

    // print information
    large[0] = 0;

    for (i = 0 ; i < count ; i++) {
        Q_snprintf(small, sizeof(small), "%3i %s\n",
                   game.clients[index[i]].ps.stats[STAT_FRAGS],
                   game.clients[index[i]].pers.netname);
        if (strlen(small) + strlen(large) > sizeof(large) - 100) {
            // can't print all of them in one packet
            strcat(large, "...\n");
            break;
        }
        strcat(large, small);
    }

    gi.cprintf(ent, PRINT_HIGH, "%s\n%i players\n", large, count);
}

/*
=================
Cmd_Taunt_f

Quake III's gesture key (+button3; issue #30): the taunt, which a Quake III
model plays as its gesture (client q3player.c), with the character's own
taunt in its voice on a Quake III map - "*taunt.wav", sound/player/<model>/
taunt.wav (q3player.c Q3P_SexedSound). Quake II's models have no taunt to
say, so elsewhere it is the animation alone, as "wave 2" was. One at a time:
pressed again while it plays, nothing.
=================
*/
void Cmd_Taunt_f(edict_t *ent)
{
    gclient_t *client = ent->client;

    if (ent->health <= 0 || ent->deadflag || client->resp.spectator)
        return;
    if (client->ps.pmove.pm_flags & PMF_DUCKED)
        return;
    if (client->anim_priority > ANIM_WAVE)
        return;
    if (client->anim_priority == ANIM_WAVE && ent->s.frame < client->anim_end)
        return;

    client->anim_priority = ANIM_WAVE;
    ent->s.frame = FRAME_taunt01 - 1;
    client->anim_end = FRAME_taunt17;

    if (level.q3map)
        gi.sound(ent, CHAN_VOICE, gi.soundindex("*taunt.wav"), 1, ATTN_NORM, 0);
}

/*
=================
Cmd_Wave_f
=================
*/
void Cmd_Wave_f(edict_t *ent)
{
    int     i;

    i = atoi(gi.argv(1));

    // can't wave when ducked
    if (ent->client->ps.pmove.pm_flags & PMF_DUCKED)
        return;

    if (ent->client->anim_priority > ANIM_WAVE)
        return;

    ent->client->anim_priority = ANIM_WAVE;

    switch (i) {
    case 0:
        gi.cprintf(ent, PRINT_HIGH, "flipoff\n");
        ent->s.frame = FRAME_flip01 - 1;
        ent->client->anim_end = FRAME_flip12;
        break;
    case 1:
        gi.cprintf(ent, PRINT_HIGH, "salute\n");
        ent->s.frame = FRAME_salute01 - 1;
        ent->client->anim_end = FRAME_salute11;
        break;
    case 2:
        gi.cprintf(ent, PRINT_HIGH, "taunt\n");
        ent->s.frame = FRAME_taunt01 - 1;
        ent->client->anim_end = FRAME_taunt17;
        break;
    case 3:
        gi.cprintf(ent, PRINT_HIGH, "wave\n");
        ent->s.frame = FRAME_wave01 - 1;
        ent->client->anim_end = FRAME_wave11;
        break;
    case 4:
    default:
        gi.cprintf(ent, PRINT_HIGH, "point\n");
        ent->s.frame = FRAME_point01 - 1;
        ent->client->anim_end = FRAME_point12;
        break;
    }
}

/*
==================
Cmd_Say_f
==================
*/
void Cmd_Say_f(edict_t *ent, bool team, bool arg0)
{
    int     i, j;
    edict_t *other;
    char    *p;
    char    text[2048];
    gclient_t *cl;

    if (gi.argc() < 2 && !arg0)
        return;

    // team deathmatch and CTF have red and blue (g_bot.c); otherwise only
    // model/skin teams make say_team a team message
    if (!G_TeamPlay() && !((int)(dmflags->value) & (DF_MODELTEAMS | DF_SKINTEAMS)))
        team = false;

    if (team)
        Q_snprintf(text, sizeof(text), "(%s): ", ent->client->pers.netname);
    else
        Q_snprintf(text, sizeof(text), "%s: ", ent->client->pers.netname);

    if (arg0) {
        strcat(text, gi.argv(0));
        strcat(text, " ");
        strcat(text, gi.args());
    } else {
        p = gi.args();

        if (*p == '"') {
            p++;
            p[strlen(p) - 1] = 0;
        }
        strcat(text, p);
    }

    // don't let text be too long for malicious reasons
    if (strlen(text) > 150)
        text[150] = 0;

    strcat(text, "\n");

    if (flood_msgs->value) {
        cl = ent->client;

        if (level.time < cl->flood_locktill) {
            gi.cprintf(ent, PRINT_HIGH, "You can't talk for %d more seconds\n",
                       (int)(cl->flood_locktill - level.time));
            return;
        }
        i = cl->flood_whenhead - flood_msgs->value + 1;
        if (i < 0)
            i = (sizeof(cl->flood_when) / sizeof(cl->flood_when[0])) + i;
        if (cl->flood_when[i] &&
            level.time - cl->flood_when[i] < flood_persecond->value) {
            cl->flood_locktill = level.time + flood_waitdelay->value;
            gi.cprintf(ent, PRINT_CHAT, "Flood protection:  You can't talk for %d seconds.\n",
                       (int)flood_waitdelay->value);
            return;
        }
        cl->flood_whenhead = (cl->flood_whenhead + 1) %
                             (sizeof(cl->flood_when) / sizeof(cl->flood_when[0]));
        cl->flood_when[cl->flood_whenhead] = level.time;
    }

    if (dedicated->value)
        gi.cprintf(NULL, PRINT_CHAT, "%s", text);

    for (j = 1; j <= game.maxclients; j++) {
        other = &g_edicts[j];
        if (!other->inuse)
            continue;
        if (!other->client)
            continue;
        if (team) {
            if (!OnSameTeam(ent, other))
                continue;
        }
        gi.cprintf(other, PRINT_CHAT, "%s", text);
    }
}

void Cmd_PlayerList_f(edict_t *ent)
{
    int i;
    char st[80];
    char text[1400];
    edict_t *e2;

    // connect time, ping, score, name
    *text = 0;
    for (i = 0, e2 = g_edicts + 1; i < maxclients->value; i++, e2++) {
        if (!e2->inuse)
            continue;

        Q_snprintf(st, sizeof(st), "%02d:%02d %4d %3d %s%s\n",
                   (level.framenum - e2->client->resp.enterframe) / 600,
                   ((level.framenum - e2->client->resp.enterframe) % 600) / 10,
                   e2->client->ping,
                   e2->client->resp.score,
                   e2->client->pers.netname,
                   e2->client->resp.spectator ? " (spectator)" : "");
        if (strlen(text) + strlen(st) > sizeof(text) - 50) {
            sprintf(text + strlen(text), "And more...\n");
            gi.cprintf(ent, PRINT_HIGH, "%s", text);
            return;
        }
        strcat(text, st);
    }
    gi.cprintf(ent, PRINT_HIGH, "%s", text);
}


/*
=================
ClientCommand
=================
*/
void ClientCommand(edict_t *ent)
{
    char    *cmd;

    if (!ent->client)
        return;     // not fully in game yet

    cmd = gi.argv(0);

    // a Quake III server joined: its commands (g_q3demo.c LIVE)
    if (Q3Demo_Live()) {
        Q3Demo_ClientCommand(ent);
        return;
    }

    // a Quake 1 or Quake III demo playing back takes nothing (g_q1demo.c, g_q3demo.c)
    if (Q1Demo_Active() || Q3Demo_Active())
        return;

    // a Quake 1 level run by its progs takes its own commands (weapons by
    // impulse, kill, god...); talk and the player list fall through
    if (Q1VM_Active() && Q1VM_ClientCommand(ent))
        return;

    if (Q_stricmp(cmd, "players") == 0) {
        Cmd_Players_f(ent);
        return;
    }
    if (Q_stricmp(cmd, "say") == 0) {
        Cmd_Say_f(ent, false, false);
        return;
    }
    // Team Arena's voice chats: vsay, vsay_team, vtell, vosay... (g_ta.c)
    if ((cmd[0] == 'v' || cmd[0] == 'V') && TA_VoiceCommand(ent, cmd))
        return;
    if (Q_stricmp(cmd, "say_team") == 0) {
        Cmd_Say_f(ent, true, false);
        return;
    }
    if (Q_stricmp(cmd, "score") == 0) {
        Cmd_Score_f(ent);
        return;
    }
    if (Q_stricmp(cmd, "help") == 0) {
        Cmd_Help_f(ent);
        return;
    }

    if (level.intermission_framenum)
        return;

    if (Q_stricmp(cmd, "use") == 0)
        Cmd_Use_f(ent);
    else if (Q_stricmp(cmd, "drop") == 0)
        Cmd_Drop_f(ent);
    else if (Q_stricmp(cmd, "give") == 0)
        Cmd_Give_f(ent);
    else if (Q_stricmp(cmd, "god") == 0)
        Cmd_God_f(ent);
    else if (Q_stricmp(cmd, "notarget") == 0)
        Cmd_Notarget_f(ent);
    else if (Q_stricmp(cmd, "noclip") == 0)
        Cmd_Noclip_f(ent);
    else if (Q_stricmp(cmd, "setpos") == 0)
        Cmd_SetPos_f(ent);
    else if (Q_stricmp(cmd, "spawnmonster") == 0)
        Cmd_SpawnMonster_f(ent);
    else if (Q_stricmp(cmd, "firetarget") == 0)
        Cmd_FireTarget_f(ent);
    else if (Q_stricmp(cmd, "whatisit") == 0)
        Cmd_WhatIsIt_f(ent);
    else if (Q_stricmp(cmd, "killmonsters") == 0)
        Cmd_KillMonsters_f(ent);
    else if (Q_stricmp(cmd, "nav") == 0)
        Cmd_Nav_f(ent);
    else if (Q_stricmp(cmd, "inven") == 0)
        Cmd_Inven_f(ent);
    else if (Q_stricmp(cmd, "invnext") == 0)
        SelectNextItem(ent, -1, true);
    else if (Q_stricmp(cmd, "invprev") == 0)
        SelectPrevItem(ent, -1);
    else if (Q_stricmp(cmd, "invnextw") == 0)
        SelectNextItem(ent, IT_WEAPON, true);
    else if (Q_stricmp(cmd, "invprevw") == 0)
        SelectPrevItem(ent, IT_WEAPON);
    else if (Q_stricmp(cmd, "invnextp") == 0)
        SelectNextItem(ent, IT_POWERUP, true);
    else if (Q_stricmp(cmd, "invprevp") == 0)
        SelectPrevItem(ent, IT_POWERUP);
    else if (Q_stricmp(cmd, "invuse") == 0)
        Cmd_InvUse_f(ent);
    else if (Q_stricmp(cmd, "invdrop") == 0)
        Cmd_InvDrop_f(ent);
    else if (Q_stricmp(cmd, "weapprev") == 0)
        Cmd_WeapPrev_f(ent);
    else if (Q_stricmp(cmd, "weapnext") == 0)
        Cmd_WeapNext_f(ent);
    else if (Q_stricmp(cmd, "weaplast") == 0)
        Cmd_WeapLast_f(ent);
    else if (Q_stricmp(cmd, "kill") == 0)
        Cmd_Kill_f(ent);
    else if (Q_stricmp(cmd, "putaway") == 0)
        Cmd_PutAway_f(ent);
    else if (Q_stricmp(cmd, "taunt") == 0)
        Cmd_Taunt_f(ent);
    else if (Q_stricmp(cmd, "useitem") == 0)
        Q3_UseHoldable(ent);
    else if (Q_stricmp(cmd, "wave") == 0)
        Cmd_Wave_f(ent);
    else if (Q_stricmp(cmd, "team") == 0)
        Team_Command(ent);
    else if (Q_stricmp(cmd, "playerlist") == 0)
        Cmd_PlayerList_f(ent);
    /* Anything else was Quake II's chat: a mistyped console command or cvar
       went out to everyone as something you said (Matt, 2026-11-26:
       "pt_q3_cloud_shadow 1" came out as "MinusHuman1: pt_q3_cloud_shadow 1").
       Now it is unknown, as Quake III had it; chat is say / say_team or the
       talk keys. */
    else
        gi.cprintf(ent, PRINT_HIGH, "Unknown command \"%s\"\n", cmd);
}
