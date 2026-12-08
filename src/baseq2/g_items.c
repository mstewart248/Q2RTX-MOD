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


bool        Pickup_Weapon(edict_t *ent, edict_t *other);
void        Use_Weapon(edict_t *ent, gitem_t *inv);
void        Drop_Weapon(edict_t *ent, gitem_t *inv);

void Weapon_Blaster(edict_t *ent);
void Weapon_Shotgun(edict_t *ent);
void Weapon_SuperShotgun(edict_t *ent);
void Weapon_Machinegun(edict_t *ent);
void Weapon_Chaingun(edict_t *ent);
void Weapon_HyperBlaster(edict_t *ent);
void Weapon_RocketLauncher(edict_t *ent);
void Weapon_Grenade(edict_t *ent);
void Weapon_GrenadeLauncher(edict_t *ent);
void Weapon_Railgun(edict_t *ent);
void Weapon_BFG(edict_t *ent);
void Weapon_FlareGun(edict_t *ent);
void Weapon_Ionripper(edict_t *ent);
void Weapon_Phalanx(edict_t *ent);
void Weapon_ChainFist(edict_t *ent);
void Weapon_Heatbeam(edict_t *ent);
void Weapon_Tesla(edict_t *ent);
void Weapon_Disintegrator(edict_t *ent);
void Weapon_Trap(edict_t *ent);

gitem_armor_t jacketarmor_info  = { 25,  50, .30, .00, ARMOR_JACKET};
gitem_armor_t combatarmor_info  = { 50, 100, .60, .30, ARMOR_COMBAT};
gitem_armor_t bodyarmor_info    = {100, 200, .80, .60, ARMOR_BODY};

static int  jacket_armor_index;
static int  combat_armor_index;
static int  body_armor_index;
static int  power_screen_index;
static int  power_shield_index;

#define HEALTH_IGNORE_MAX   1
#define HEALTH_TIMED        2

void Use_Quad(edict_t *ent, gitem_t *item);
void Use_Double(edict_t *ent, gitem_t *item);
void Use_QuadFire(edict_t *ent, gitem_t *item);
void Use_Breather(edict_t *ent, gitem_t *item);
void Use_Envirosuit(edict_t *ent, gitem_t *item);
void Use_Invulnerability(edict_t *ent, gitem_t *item);
void Use_Silencer(edict_t *ent, gitem_t *item);
static int  quad_drop_timeout_hack;

// [rerelease] SPAWNFLAG_ITEM_TOSS_SPAWN: a trigger-spawned item is thrown out
// (forward and up) when it appears instead of just blinking in
#define ITEM_TOSS_SPAWN         0x00000004
#define ITEM_SPAWNFLAGS_MAX     0x00000008

// set while Item_TriggeredSpawn drops an item, see droptofloor
static bool item_triggered_spawning;

//======================================================================

/*
===============
GetItemByIndex
===============
*/
gitem_t *GetItemByIndex(int index)
{
    if (index == 0 || index >= game.num_items)
        return NULL;

    return &itemlist[index];
}


/*
===============
FindItemByClassname

===============
*/
gitem_t *FindItemByClassname(char *classname)
{
    int     i;
    gitem_t *it;

    it = itemlist;
    for (i = 0 ; i < game.num_items ; i++, it++) {
        if (!it->classname)
            continue;
        if (!Q_stricmp(it->classname, classname))
            return it;
    }

    return NULL;
}

/*
===============
FindItem

===============
*/
gitem_t *FindItem(char *pickup_name)
{
    int     i;
    gitem_t *it;

    it = itemlist;
    for (i = 0 ; i < game.num_items ; i++, it++) {
        if (!it->pickup_name)
            continue;
        if (!Q_stricmp(it->pickup_name, pickup_name))
            return it;
    }

    return NULL;
}

//======================================================================

void DoRespawn(edict_t *ent)
{
    if (ent->team) {
        edict_t *master;
        int count;
        int choice;

        master = ent->teammaster;

        for (count = 0, ent = master; ent; ent = ent->chain, count++)
            ;

        choice = Q_rand_uniform(count);

        for (count = 0, ent = master; count < choice; ent = ent->chain, count++)
            ;
    }

    ent->svflags &= ~SVF_NOCLIENT;
    ent->solid = SOLID_TRIGGER;
    gi.linkentity(ent);

    // send an effect
    ent->s.event = EV_ITEM_RESPAWN;

    Q3_ItemRespawned(ent);  // the quad's, to everyone, on a Quake III map
}

void SetRespawn(edict_t *ent, float delay)
{
    // a Quake III item's "wait" (and "random") override its respawn time
    if (level.q3map && ent->wait > 0) {
        delay = ent->wait + crandom() * ent->random;
        if (delay < 1)
            delay = 1;
    }

    ent->flags |= FL_RESPAWN;
    ent->svflags |= SVF_NOCLIENT;
    ent->solid = SOLID_NOT;
    ent->nextthink = level.framenum + delay * BASE_FRAMERATE;
    ent->think = DoRespawn;
    gi.linkentity(ent);
}


//======================================================================

/*
The items the rerelease picks up with Pickup_Powerup, i.e. the ones its
instant-items rule applies to. This tree also routes ammo_nuke, the spheres,
the flashlight and the compass through Pickup_Powerup; the rerelease gives
those their own pickups, so they are left out here.
*/
static bool Powerup_IsInstant(const gitem_t *it)
{
    return it->use == Use_Quad || it->use == Use_Invulnerability ||
           it->use == Use_Silencer || it->use == Use_Breather ||
           it->use == Use_Envirosuit || it->use == Use_Invisibility ||
           it->use == Use_IR || it->use == Use_Double || it->use == Use_QuadFire;
}

/*
Those that take effect the moment they are picked up, with or without
DF_INSTANT_ITEMS (Matt, 2026-11-17):
- on a Quake III map: Quake III had no powerup inventory, and its quad,
  invisibility and suit spawn as Quake II's inventory items (g_q3.c)
- picked up by a bot, which never uses one from its inventory (g_bot.c), so
  a bot's quad did nothing
*/
static bool Powerup_UseAtPickup(const edict_t *ent, const edict_t *other)
{
    return Powerup_IsInstant(ent->item) && (level.q3map || Bot_IsBot(other));
}

bool Pickup_Powerup(edict_t *ent, edict_t *other)
{
    int     quantity;

    quantity = other->client->pers.inventory[ITEM_INDEX(ent->item)];
    if ((skill->value == 1 && quantity >= 2) || (skill->value >= 2 && quantity >= 1))
        return false;

    if ((coop->value) && (ent->item->flags & IT_STAY_COOP) && (quantity > 0))
        return false;

    other->client->pers.inventory[ITEM_INDEX(ent->item)]++;

    if (deathmatch->value) {
        // dropped by a dying player on a Quake III map with count seconds
        // left (g_q3.c Q3_TossPowerups): taken at once, for those seconds -
        // only the quad, invisibility and environment suit, whose uses take
        // the carried time (Powerup_Timeout)
        bool carried = (ent->spawnflags & DROPPED_PLAYER_ITEM) && ent->count > 0 &&
                       (ent->item->use == Use_Quad || ent->item->use == Use_Envirosuit ||
                        ent->item->use == Use_Invisibility);

        if (!(ent->spawnflags & DROPPED_ITEM))
            SetRespawn(ent, ent->item->quantity);
        if (((int)dmflags->value & DF_INSTANT_ITEMS) || ((ent->item->use == Use_Quad) && (ent->spawnflags & DROPPED_PLAYER_ITEM)) ||
            carried || Powerup_UseAtPickup(ent, other)) {
            if (carried)
                quad_drop_timeout_hack = ent->count * BASE_FRAMERATE;
            else if ((ent->item->use == Use_Quad) && (ent->spawnflags & DROPPED_PLAYER_ITEM))
                quad_drop_timeout_hack = ent->nextthink - level.framenum;
            ent->item->use(other, ent->item);
        }
    } else if ((level.instantitems || Powerup_UseAtPickup(ent, other)) && Powerup_IsInstant(ent->item)) {
        // [rerelease] the N64 had no inventory: on its maps (and any map with
        // worldspawn "instantitems") a powerup takes effect the moment it is
        // picked up (IsInstantItemsEnabled)
        ent->item->use(other, ent->item);
    }

    return true;
}

void Drop_General(edict_t *ent, gitem_t *item)
{
    Drop_Item(ent, item);
    ent->client->pers.inventory[ITEM_INDEX(item)]--;
    ValidateSelectedItem(ent);
}


//======================================================================

bool Pickup_Adrenaline(edict_t *ent, edict_t *other)
{
    if (!deathmatch->value)
        other->max_health += 1;

    if (other->health < other->max_health)
        other->health = other->max_health;

    if (!(ent->spawnflags & DROPPED_ITEM) && (deathmatch->value))
        SetRespawn(ent, ent->item->quantity);

    return true;
}

bool Pickup_AncientHead(edict_t *ent, edict_t *other)
{
    other->max_health += 2;

    if (!(ent->spawnflags & DROPPED_ITEM) && (deathmatch->value))
        SetRespawn(ent, ent->item->quantity);

    return true;
}

bool Pickup_Bandolier(edict_t *ent, edict_t *other)
{
    gitem_t *item;
    int     index;

    if (other->client->pers.max_bullets < 250)
        other->client->pers.max_bullets = 250;
    if (other->client->pers.max_shells < 150)
        other->client->pers.max_shells = 150;
    if (other->client->pers.max_cells < 250)
        other->client->pers.max_cells = 250;
    if (other->client->pers.max_slugs < 75)
        other->client->pers.max_slugs = 75;
    if (other->client->pers.max_magslug < 75)
        other->client->pers.max_magslug = 75;

    item = FindItem("Bullets");
    if (item) {
        index = ITEM_INDEX(item);
        other->client->pers.inventory[index] += item->quantity;
        if (other->client->pers.inventory[index] > other->client->pers.max_bullets)
            other->client->pers.inventory[index] = other->client->pers.max_bullets;
    }

    item = FindItem("Shells");
    if (item) {
        index = ITEM_INDEX(item);
        other->client->pers.inventory[index] += item->quantity;
        if (other->client->pers.inventory[index] > other->client->pers.max_shells)
            other->client->pers.inventory[index] = other->client->pers.max_shells;
    }

    if (!(ent->spawnflags & DROPPED_ITEM) && (deathmatch->value))
        SetRespawn(ent, ent->item->quantity);

    return true;
}

bool Pickup_Pack(edict_t *ent, edict_t *other)
{
    gitem_t *item;
    int     index;

    if (other->client->pers.max_bullets < 300)
        other->client->pers.max_bullets = 300;
    if (other->client->pers.max_shells < 200)
        other->client->pers.max_shells = 200;
    if (other->client->pers.max_rockets < 100)
        other->client->pers.max_rockets = 100;
    if (other->client->pers.max_grenades < 100)
        other->client->pers.max_grenades = 100;
    if (other->client->pers.max_cells < 300)
        other->client->pers.max_cells = 300;
    if (other->client->pers.max_slugs < 100)
        other->client->pers.max_slugs = 100;
    if (other->client->pers.max_magslug < 100)
        other->client->pers.max_magslug = 100;

    item = FindItem("Bullets");
    if (item) {
        index = ITEM_INDEX(item);
        other->client->pers.inventory[index] += item->quantity;
        if (other->client->pers.inventory[index] > other->client->pers.max_bullets)
            other->client->pers.inventory[index] = other->client->pers.max_bullets;
    }

    item = FindItem("Shells");
    if (item) {
        index = ITEM_INDEX(item);
        other->client->pers.inventory[index] += item->quantity;
        if (other->client->pers.inventory[index] > other->client->pers.max_shells)
            other->client->pers.inventory[index] = other->client->pers.max_shells;
    }

    item = FindItem("Cells");
    if (item) {
        index = ITEM_INDEX(item);
        other->client->pers.inventory[index] += item->quantity;
        if (other->client->pers.inventory[index] > other->client->pers.max_cells)
            other->client->pers.inventory[index] = other->client->pers.max_cells;
    }

    item = FindItem("Grenades");
    if (item) {
        index = ITEM_INDEX(item);
        other->client->pers.inventory[index] += item->quantity;
        if (other->client->pers.inventory[index] > other->client->pers.max_grenades)
            other->client->pers.inventory[index] = other->client->pers.max_grenades;
    }

    item = FindItem("Rockets");
    if (item) {
        index = ITEM_INDEX(item);
        other->client->pers.inventory[index] += item->quantity;
        if (other->client->pers.inventory[index] > other->client->pers.max_rockets)
            other->client->pers.inventory[index] = other->client->pers.max_rockets;
    }

    item = FindItem("Slugs");
    if (item) {
        index = ITEM_INDEX(item);
        other->client->pers.inventory[index] += item->quantity;
        if (other->client->pers.inventory[index] > other->client->pers.max_slugs)
            other->client->pers.inventory[index] = other->client->pers.max_slugs;
    }

    item = FindItem("Mag Slug");
    if (item) {
        index = ITEM_INDEX(item);
        other->client->pers.inventory[index] += item->quantity;
        if (other->client->pers.inventory[index] > other->client->pers.max_magslug)
            other->client->pers.inventory[index] = other->client->pers.max_magslug;
    }

    if (!(ent->spawnflags & DROPPED_ITEM) && (deathmatch->value))
        SetRespawn(ent, ent->item->quantity);

    return true;
}

//======================================================================

void Use_Quad(edict_t *ent, gitem_t *item)
{
    int     timeout;

    ent->client->pers.inventory[ITEM_INDEX(item)]--;
    ValidateSelectedItem(ent);

    if (quad_drop_timeout_hack) {
        timeout = quad_drop_timeout_hack;
        quad_drop_timeout_hack = 0;
    } else {
        timeout = 300;
    }

    if (ent->client->quad_framenum > level.framenum)
        ent->client->quad_framenum += timeout;
    else
        ent->client->quad_framenum = level.framenum + timeout;

    gi.sound(ent, CHAN_ITEM, Q3_QuadUseSound(), 1, ATTN_NORM, 0);   // Quake III's on its maps
}

// Double Damage (rogue). Shares quad's drop-timeout hack so a dropped one keeps
// its remaining time, exactly as Use_Quad does.
void Use_Double(edict_t *ent, gitem_t *item)
{
    int     timeout;

    ent->client->pers.inventory[ITEM_INDEX(item)]--;
    ValidateSelectedItem(ent);

    if (quad_drop_timeout_hack) {
        timeout = quad_drop_timeout_hack;
        quad_drop_timeout_hack = 0;
    } else {
        timeout = 300;
    }

    if (ent->client->double_framenum > level.framenum)
        ent->client->double_framenum += timeout;
    else
        ent->client->double_framenum = level.framenum + timeout;

    gi.sound(ent, CHAN_ITEM, gi.soundindex("misc/ddamage1.wav"), 1, ATTN_NORM, 0);
}

// DualFire Damage (xatrix). Does not multiply damage - it makes every weapon
// run its think twice per frame, which is handled in Weapon_Generic.
void Use_QuadFire(edict_t *ent, gitem_t *item)
{
    int     timeout;

    ent->client->pers.inventory[ITEM_INDEX(item)]--;
    ValidateSelectedItem(ent);

    if (quad_drop_timeout_hack) {
        timeout = quad_drop_timeout_hack;
        quad_drop_timeout_hack = 0;
    } else {
        timeout = 300;
    }

    if (ent->client->quadfire_framenum > level.framenum)
        ent->client->quadfire_framenum += timeout;
    else
        ent->client->quadfire_framenum = level.framenum + timeout;

    gi.sound(ent, CHAN_ITEM, gi.soundindex("items/quadfire1.wav"), 1, ATTN_NORM, 0);
}

//======================================================================

/*
=================
Use_Flashlight

The Reckoning's item_flashlight (xswamp). The flashlight ITSELF already
existed here - FL_FLASHLIGHT, STAT_FLASHLIGHT and V_Flashlight() came in
with trigger_flashlight - so the item only has to toggle it.

Unlike every other powerup this is NOT consumed: you keep the torch and
switch it on and off, so the inventory count is deliberately left alone.
=================
*/
void Use_Flashlight(edict_t *ent, gitem_t *item)
{
    P_ToggleFlashlight(ent, !(ent->flags & FL_FLASHLIGHT));
}

void Use_Breather(edict_t *ent, gitem_t *item)
{
    ent->client->pers.inventory[ITEM_INDEX(item)]--;
    ValidateSelectedItem(ent);

    if (ent->client->breather_framenum > level.framenum)
        ent->client->breather_framenum += 300;
    else
        ent->client->breather_framenum = level.framenum + 300;

//  gi.sound(ent, CHAN_ITEM, gi.soundindex("items/damage.wav"), 1, ATTN_NORM, 0);
}

//======================================================================

/*
=================
Powerup_Timeout

The frames a powerup's use gives: what a dropped one carried
(quad_drop_timeout_hack, set by Pickup_Powerup just before the use), else
its own. For the uses outside Use_Quad and its two copies.
=================
*/
int Powerup_Timeout(int normal)
{
    int timeout = quad_drop_timeout_hack ? quad_drop_timeout_hack : normal;

    quad_drop_timeout_hack = 0;
    return timeout;
}

void Use_Envirosuit(edict_t *ent, gitem_t *item)
{
    int timeout;

    ent->client->pers.inventory[ITEM_INDEX(item)]--;
    ValidateSelectedItem(ent);

    timeout = Powerup_Timeout(300);
    if (ent->client->enviro_framenum > level.framenum)
        ent->client->enviro_framenum += timeout;
    else
        ent->client->enviro_framenum = level.framenum + timeout;

//  gi.sound(ent, CHAN_ITEM, gi.soundindex("items/damage.wav"), 1, ATTN_NORM, 0);
}

//======================================================================

void    Use_Invulnerability(edict_t *ent, gitem_t *item)
{
    ent->client->pers.inventory[ITEM_INDEX(item)]--;
    ValidateSelectedItem(ent);

    if (ent->client->invincible_framenum > level.framenum)
        ent->client->invincible_framenum += 300;
    else
        ent->client->invincible_framenum = level.framenum + 300;

    gi.sound(ent, CHAN_ITEM, gi.soundindex("items/protect.wav"), 1, ATTN_NORM, 0);
}

//======================================================================

void    Use_Silencer(edict_t *ent, gitem_t *item)
{
    ent->client->pers.inventory[ITEM_INDEX(item)]--;
    ValidateSelectedItem(ent);
    ent->client->silencer_shots += 30;

//  gi.sound(ent, CHAN_ITEM, gi.soundindex("items/damage.wav"), 1, ATTN_NORM, 0);
}

//======================================================================

// item_legacy_head - a rerelease easter egg that raises max health by 5.
bool Pickup_LegacyHead(edict_t *ent, edict_t *other)
{
    other->max_health += 5;
    other->health += 5;

    if (!(ent->spawnflags & DROPPED_ITEM) && deathmatch->value)
        SetRespawn(ent, ent->item->quantity);

    return true;
}

// item_foodcube - not placed by any map; the trap coughs one up after it
// digests something, with count carrying a fraction of the victim's mass.
void SP_item_foodcube(edict_t *self)
{
    if (deathmatch->value && ((int)dmflags->value & DF_NO_HEALTH)) {
        G_FreeEdict(self);
        return;
    }

    self->model = "models/objects/trapfx/tris.md2";
    SpawnItem(self, FindItem("Health"));
    self->spawnflags |= DROPPED_ITEM;
    self->style = HEALTH_IGNORE_MAX;
    self->classname = "foodcube";
}

bool Pickup_Key(edict_t *ent, edict_t *other)
{
    if (coop->value) {
        // [rerelease] explosive charges (q64/complex, orbit, station) are
        // several of a kind like power cubes, so each carries its own cube bit
        if (strcmp(ent->classname, "key_power_cube") == 0 || strcmp(ent->classname, "key_explosive_charges") == 0) {
            if (other->client->pers.power_cubes & ((ent->spawnflags & 0x0000ff00) >> 8))
                return false;
            other->client->pers.inventory[ITEM_INDEX(ent->item)]++;
            other->client->pers.power_cubes |= ((ent->spawnflags & 0x0000ff00) >> 8);
        } else {
            if (other->client->pers.inventory[ITEM_INDEX(ent->item)])
                return false;
            other->client->pers.inventory[ITEM_INDEX(ent->item)] = 1;
        }
        return true;
    }
    other->client->pers.inventory[ITEM_INDEX(ent->item)]++;
    return true;
}

//======================================================================

bool Add_Ammo(edict_t *ent, gitem_t *item, int count)
{
    int         index;
    int         max;

    if (!ent->client)
        return false;

    if (item->tag == AMMO_BULLETS)
        max = ent->client->pers.max_bullets;
    else if (item->tag == AMMO_SHELLS)
        max = ent->client->pers.max_shells;
    else if (item->tag == AMMO_ROCKETS)
        max = ent->client->pers.max_rockets;
    else if (item->tag == AMMO_GRENADES)
        max = ent->client->pers.max_grenades;
    else if (item->tag == AMMO_CELLS)
        max = ent->client->pers.max_cells;
    else if (item->tag == AMMO_SLUGS)
        max = ent->client->pers.max_slugs;
    else if (item->tag == AMMO_MAGSLUG)
        max = ent->client->pers.max_magslug;
    else if (item->tag == AMMO_TESLA)
        max = ent->client->pers.max_tesla;
    else if (item->tag == AMMO_DISRUPTOR)
        max = ent->client->pers.max_disruptor;
    else if (item->tag == AMMO_TRAP)
        max = ent->client->pers.max_trap;
    else if (item->tag == AMMO_FLECHETTES)
        max = ent->client->pers.max_flechettes;
    else if (item->tag == AMMO_PROX)
        max = ent->client->pers.max_prox;
    else if (item->tag == AMMO_Q3_LIGHTNING)
        max = ent->client->pers.max_q3_lightning;
    else if (item->tag == AMMO_Q3_BFG)
        max = ent->client->pers.max_q3_bfg;
    else if (item->tag == AMMO_Q3_NAILS)
        max = ent->client->pers.max_q3_nails;
    else if (item->tag == AMMO_Q3_MINES)
        max = ent->client->pers.max_q3_mines;
    else if (item->tag == AMMO_Q3_BELT)
        max = ent->client->pers.max_q3_belt;
    else
        return false;

    index = ITEM_INDEX(item);

    if (ent->client->pers.inventory[index] == max)
        return false;

    ent->client->pers.inventory[index] += count;

    if (ent->client->pers.inventory[index] > max)
        ent->client->pers.inventory[index] = max;

    return true;
}

/*
"give unlimited": fill every ammo type to the player's current max. Called
each frame from ClientEndServerFrame, so the weapon code still spends ammo as
usual but the next frame puts it back; no single shot costs more than a max
(the BFG's 50 cells is the largest), so a gun never sees itself run dry.
Covers grenades, traps, tesla, prox (ammo used as weapons) and the power
armour's cells too.
*/
void G_RefillUnlimitedAmmo(edict_t *ent)
{
    int         i;
    gitem_t     *it;

    if (!ent->client || !(ent->flags & FL_UNLIMITED_AMMO))
        return;

    for (i = 0 ; i < game.num_items ; i++) {
        it = itemlist + i;
        if (!it->pickup || !(it->flags & IT_AMMO))
            continue;
        Add_Ammo(ent, it, 9999);
    }
}

bool Pickup_Ammo(edict_t *ent, edict_t *other)
{
    int         oldcount;
    int         count;
    bool        weapon;

    // Quake III's guns take Quake III's amounts from the box (g_q3weap.c),
    // Quake's Quake's (g_q1weap.c)
    if (level.q3_weapons && Q3W_PlayerQ3(other))
        return Q3W_PickupAmmo(ent, other);
    if (Q1W_PlayerQ1(other))
        return Q1W_PickupAmmo(ent, other);

    weapon = (ent->item->flags & IT_WEAPON);
    if ((weapon) && ((int)dmflags->value & DF_INFINITE_AMMO))
        count = 1000;
    else if (ent->count)
        count = ent->count;
    else
        count = ent->item->quantity;

    oldcount = other->client->pers.inventory[ITEM_INDEX(ent->item)];

    if (!Add_Ammo(other, ent->item, count))
        return false;

    if (weapon && !oldcount && G_AutoSwitch(other)) {
        if (other->client->pers.weapon != ent->item && (!deathmatch->value || other->client->pers.weapon == FindItem("blaster")))
            other->client->newweapon = ent->item;
    }

    if (!(ent->spawnflags & (DROPPED_ITEM | DROPPED_PLAYER_ITEM)) && (deathmatch->value))
        SetRespawn(ent, 30);
    return true;
}

void Drop_Ammo(edict_t *ent, gitem_t *item)
{
    edict_t *dropped;
    int     index;

    index = ITEM_INDEX(item);
    dropped = Drop_Item(ent, item);
    if (ent->client->pers.inventory[index] >= item->quantity)
        dropped->count = item->quantity;
    else
        dropped->count = ent->client->pers.inventory[index];

    if (ent->client->pers.weapon &&
        ent->client->pers.weapon->tag == AMMO_GRENADES &&
        item->tag == AMMO_GRENADES &&
        ent->client->pers.inventory[index] - dropped->count <= 0) {
        gi.cprintf(ent, PRINT_HIGH, "Can't drop current weapon\n");
        G_FreeEdict(dropped);
        return;
    }

    ent->client->pers.inventory[index] -= dropped->count;
    ValidateSelectedItem(ent);
}


//======================================================================

void MegaHealth_think(edict_t *self)
{
    if (self->owner->health > self->owner->max_health) {
        self->nextthink = level.framenum + 1 * BASE_FRAMERATE;
        self->owner->health -= 1;
        return;
    }

    if (!(self->spawnflags & DROPPED_ITEM) && (deathmatch->value))
        SetRespawn(self, 20);
    else
        G_FreeEdict(self);
}

bool Pickup_Health(edict_t *ent, edict_t *other)
{
    // Quake III map with its own amounts (g_q3.c)
    if (level.q3map && Q3_ItemRules())
        return Q3_PickupHealth(ent, other);

    if (!(ent->style & HEALTH_IGNORE_MAX))
        if (other->health >= other->max_health)
            return false;
    // Team Arena's Guard: its 200 is the most, a megahealth's too
    if (TA_HealthCap(other) && other->health >= TA_HealthCap(other))
        return false;

    other->health += ent->count;

    if (!(ent->style & HEALTH_IGNORE_MAX)) {
        if (other->health > other->max_health)
            other->health = other->max_health;
    }
    if (TA_HealthCap(other) && other->health > TA_HealthCap(other))
        other->health = TA_HealthCap(other);

    if (ent->style & HEALTH_TIMED) {
        ent->think = MegaHealth_think;
        ent->nextthink = level.framenum + 5 * BASE_FRAMERATE;
        ent->owner = other;
        ent->flags |= FL_RESPAWN;
        ent->svflags |= SVF_NOCLIENT;
        ent->solid = SOLID_NOT;
    } else {
        if (!(ent->spawnflags & DROPPED_ITEM) && (deathmatch->value))
            SetRespawn(ent, 30);
    }

    return true;
}

//======================================================================

int ArmorIndex(edict_t *ent)
{
    if (!ent->client)
        return 0;

    if (ent->client->pers.inventory[jacket_armor_index] > 0)
        return jacket_armor_index;

    if (ent->client->pers.inventory[combat_armor_index] > 0)
        return combat_armor_index;

    if (ent->client->pers.inventory[body_armor_index] > 0)
        return body_armor_index;

    return 0;
}

bool Pickup_Armor(edict_t *ent, edict_t *other)
{
    int             old_armor_index;
    gitem_armor_t   *oldinfo;
    gitem_armor_t   *newinfo;
    int             newcount;
    float           salvage;
    int             salvagecount;
    int             base_count;

    // Quake III map with its own amounts (g_q3.c)
    if (level.q3map && Q3_ItemRules())
        return Q3_PickupArmor(ent, other);

    // get info on new armor
    newinfo = (gitem_armor_t *)ent->item->info;

    old_armor_index = ArmorIndex(other);

    // [Update 1] a start_items count is the amount of armor handed over
    base_count = newinfo ? newinfo->base_count : 0;
    if (M_RereleaseGame() && ent->count)
        base_count = ent->count;

    // handle armor shards specially
    if (ent->item->tag == ARMOR_SHARD) {
        if (!old_armor_index)
            other->client->pers.inventory[jacket_armor_index] = 2;
        else
            other->client->pers.inventory[old_armor_index] += 2;
    }

    // if player has no armor, just use it
    else if (!old_armor_index) {
        other->client->pers.inventory[ITEM_INDEX(ent->item)] = base_count;
    }

    // use the better armor
    else {
        // get info on old armor
        if (old_armor_index == jacket_armor_index)
            oldinfo = &jacketarmor_info;
        else if (old_armor_index == combat_armor_index)
            oldinfo = &combatarmor_info;
        else // (old_armor_index == body_armor_index)
            oldinfo = &bodyarmor_info;

        if (newinfo->normal_protection > oldinfo->normal_protection) {
            // calc new armor values
            salvage = oldinfo->normal_protection / newinfo->normal_protection;
            salvagecount = salvage * other->client->pers.inventory[old_armor_index];
            newcount = base_count + salvagecount;
            if (newcount > newinfo->max_count)
                newcount = newinfo->max_count;

            // zero count of old armor so it goes away
            other->client->pers.inventory[old_armor_index] = 0;

            // change armor to new item with computed value
            other->client->pers.inventory[ITEM_INDEX(ent->item)] = newcount;
        } else {
            // calc new armor values
            salvage = newinfo->normal_protection / oldinfo->normal_protection;
            salvagecount = salvage * base_count;
            newcount = other->client->pers.inventory[old_armor_index] + salvagecount;
            if (newcount > oldinfo->max_count)
                newcount = oldinfo->max_count;

            // if we're already maxed out then we don't need the new armor
            if (other->client->pers.inventory[old_armor_index] >= newcount)
                return false;

            // update current armor value
            other->client->pers.inventory[old_armor_index] = newcount;
        }
    }

    if (!(ent->spawnflags & DROPPED_ITEM) && (deathmatch->value))
        SetRespawn(ent, 20);

    return true;
}

//======================================================================

int PowerArmorType(edict_t *ent)
{
    if (!ent->client)
        return POWER_ARMOR_NONE;

    if (!(ent->flags & FL_POWER_ARMOR))
        return POWER_ARMOR_NONE;

    if (ent->client->pers.inventory[power_shield_index] > 0)
        return POWER_ARMOR_SHIELD;

    if (ent->client->pers.inventory[power_screen_index] > 0)
        return POWER_ARMOR_SCREEN;

    return POWER_ARMOR_NONE;
}

void Use_PowerArmor(edict_t *ent, gitem_t *item)
{
    int     index;

    if (ent->flags & FL_POWER_ARMOR) {
        ent->flags &= ~FL_POWER_ARMOR;
        gi.sound(ent, CHAN_AUTO, gi.soundindex("misc/power2.wav"), 1, ATTN_NORM, 0);
    } else {
        index = ITEM_INDEX(FindItem("cells"));
        if (!ent->client->pers.inventory[index]) {
            gi.cprintf(ent, PRINT_HIGH, "No cells for power armor.\n");
            return;
        }
        ent->flags |= FL_POWER_ARMOR;
        gi.sound(ent, CHAN_AUTO, gi.soundindex("misc/power1.wav"), 1, ATTN_NORM, 0);
    }
}

bool Pickup_PowerArmor(edict_t *ent, edict_t *other)
{
    int     quantity;

    quantity = other->client->pers.inventory[ITEM_INDEX(ent->item)];

    other->client->pers.inventory[ITEM_INDEX(ent->item)]++;

    if (deathmatch->value) {
        if (!(ent->spawnflags & DROPPED_ITEM))
            SetRespawn(ent, ent->item->quantity);
        // auto-use for DM only if we didn't already have one
        if (!quantity)
            ent->item->use(other, ent->item);
    }

    return true;
}

void Drop_PowerArmor(edict_t *ent, gitem_t *item)
{
    if ((ent->flags & FL_POWER_ARMOR) && (ent->client->pers.inventory[ITEM_INDEX(item)] == 1))
        Use_PowerArmor(ent, item);
    Drop_General(ent, item);
}

//======================================================================

/*
===============
Touch_Item
===============
*/
void Touch_Item(edict_t *ent, edict_t *other, cplane_t *plane, csurface_t *surf)
{
    bool    taken;
    gitem_t *native = ent->item;

    if (!other->client)
        return;
    if (other->health < 1)
        return;     // dead people can't pickup
    if (!ent->item->pickup)
        return;     // not a grabbable item?
    // Team Arena's persistent powerups' rules (g_ta.c): the Scout's no armor
    if (!TA_CanPickup(ent, other))
        return;

    // a bot match's guns by player model: a pickup carrying both games' guns
    // gives each player their own (g_q3weap.c). Put back below.
    ent->item = Q3W_ItemFor(ent, other);

    taken = ent->item->pickup(ent, other);

    if (taken) {
        // flash the screen
        other->client->bonus_alpha = 0.25f;

        // show icon and name on status bar
        other->client->ps.stats[STAT_PICKUP_ICON] = gi.imageindex(ent->item->icon);
        other->client->ps.stats[STAT_PICKUP_STRING] = CS_ITEMS + ITEM_INDEX(ent->item);
        other->client->pickup_msg_framenum = level.framenum + 3.0f * BASE_FRAMERATE;

        // change selected item - unless it was used up at the pickup (instant
        // powerups), which would leave its icon in the slot with none held
        if (ent->item->use && other->client->pers.inventory[ITEM_INDEX(ent->item)] > 0)
            other->client->pers.selected_item = other->client->ps.stats[STAT_SELECTED_ITEM] = ITEM_INDEX(ent->item);

        int q3_health_sound = (ent->item->pickup == Pickup_Health) ? Q3_HealthSound(ent) : 0;

        if (Q3_PowerupPickupSound(ent, other)) {
            // a powerup on a Quake III map: Quake III's, played there
        } else if (q3_health_sound) {
            gi.sound(other, CHAN_ITEM, q3_health_sound, 1, ATTN_NORM, 0);
        } else if (ent->item->pickup == Pickup_Health) {
            if (ent->count == 2)
                gi.sound(other, CHAN_ITEM, gi.soundindex("items/s_health.wav"), 1, ATTN_NORM, 0);
            else if (ent->count == 10)
                gi.sound(other, CHAN_ITEM, gi.soundindex("items/n_health.wav"), 1, ATTN_NORM, 0);
            else if (ent->count == 25)
                gi.sound(other, CHAN_ITEM, gi.soundindex("items/l_health.wav"), 1, ATTN_NORM, 0);
            else // (ent->count == 100)
                gi.sound(other, CHAN_ITEM, gi.soundindex("items/m_health.wav"), 1, ATTN_NORM, 0);
        } else if (ent->item->pickup_sound) {
            gi.sound(other, CHAN_ITEM, gi.soundindex(ent->item->pickup_sound), 1, ATTN_NORM, 0);
        }
    }

    ent->item = native;

    if (!(ent->spawnflags & ITEM_TARGETS_USED)) {
        G_UseTargets(ent, other);
        ent->spawnflags |= ITEM_TARGETS_USED;
    }

    if (!taken)
        return;

    if (!((coop->value) && (ent->item->flags & IT_STAY_COOP)) || (ent->spawnflags & (DROPPED_ITEM | DROPPED_PLAYER_ITEM))) {
        if (ent->flags & FL_RESPAWN)
            ent->flags &= ~FL_RESPAWN;
        else
            G_FreeEdict(ent);
    }
}

//======================================================================

void drop_temp_touch(edict_t *ent, edict_t *other, cplane_t *plane, csurface_t *surf)
{
    if (other == ent->owner)
        return;

    Touch_Item(ent, other, plane, surf);
}

void drop_make_touchable(edict_t *ent)
{
    ent->touch = Touch_Item;
    if (deathmatch->value) {
        ent->nextthink = level.framenum + 29 * BASE_FRAMERATE;
        ent->think = G_FreeEdict;
    }
}

edict_t *Drop_Item(edict_t *ent, gitem_t *item)
{
    edict_t *dropped;
    vec3_t  forward, right;
    vec3_t  offset;

    dropped = G_Spawn();

    dropped->classname = item->classname;
    dropped->item = item;
    dropped->spawnflags = DROPPED_ITEM;
    dropped->s.effects = item->world_model_flags;
    dropped->s.renderfx = RF_GLOW;
    VectorSet(dropped->mins, -15, -15, -15);
    VectorSet(dropped->maxs, 15, 15, 15);
    gi.setmodel(dropped, dropped->item->world_model);
    Q3_DroppedItem(dropped);    // Quake III's quad model on its maps
    Q3W_DroppedItem(dropped);   // a gun in a match by player model: both games'
    Q3W_ItemModel(dropped);
    Q1W_ItemModel(dropped);     // Quake's guns stand on their origin
    dropped->solid = SOLID_TRIGGER;
    dropped->movetype = MOVETYPE_TOSS;
    dropped->touch = drop_temp_touch;
    dropped->owner = ent;

    if (ent->client) {
        trace_t trace;

        AngleVectors(ent->client->v_angle, forward, right, NULL);
        VectorSet(offset, 24, 0, -16);
        G_ProjectSource(ent->s.origin, offset, forward, right, dropped->s.origin);
        trace = gi.trace(ent->s.origin, dropped->mins, dropped->maxs,
                         dropped->s.origin, ent, CONTENTS_SOLID);
        VectorCopy(trace.endpos, dropped->s.origin);
    } else {
        AngleVectors(ent->s.angles, forward, right, NULL);
        VectorCopy(ent->s.origin, dropped->s.origin);
    }

    VectorScale(forward, 100, dropped->velocity);
    dropped->velocity[2] = 300;

    dropped->think = drop_make_touchable;
    dropped->nextthink = level.framenum + 1 * BASE_FRAMERATE;

    gi.linkentity(dropped);

    return dropped;
}

void Use_Item(edict_t *ent, edict_t *other, edict_t *activator)
{
    ent->svflags &= ~SVF_NOCLIENT;
    ent->use = NULL;

    if (ent->spawnflags & ITEM_NO_TOUCH) {
        ent->solid = SOLID_BBOX;
        ent->touch = NULL;
    } else {
        ent->solid = SOLID_TRIGGER;
        ent->touch = Touch_Item;
    }

    gi.linkentity(ent);
}

//======================================================================

/*
=================
Item_TriggeredSpawn / SetTriggeredSpawn

[rerelease] PGM - a TRIGGER_SPAWN item isn't placed at load at all: it waits,
unlinked, until triggered, and only then drops to the floor (from wherever it
is at that moment) - optionally thrown out first with TOSS_SPAWN (4). Power
cubes and explosive charges keep the older behaviour: placed at load, just
hidden, and revealed by Use_Item.
=================
*/
void droptofloor(edict_t *ent);

void Item_TriggeredSpawn(edict_t *self, edict_t *other, edict_t *activator)
{
    self->svflags &= ~SVF_NOCLIENT;
    self->use = NULL;

    if (self->spawnflags & ITEM_TOSS_SPAWN) {
        vec3_t  forward;

        self->movetype = MOVETYPE_TOSS;
        AngleVectors(self->s.angles, forward, NULL, NULL);
        self->s.origin[2] += 16;
        VectorScale(forward, 100, self->velocity);
        self->velocity[2] = 300;
    }

    if (strcmp(self->classname, "key_power_cube") && strcmp(self->classname, "key_explosive_charges"))
        self->spawnflags &= ITEM_NO_TOUCH;

    item_triggered_spawning = true;
    droptofloor(self);
    item_triggered_spawning = false;
}

static void SetTriggeredSpawn(edict_t *ent)
{
    // don't do anything on key_power_cubes
    if (!strcmp(ent->classname, "key_power_cube") || !strcmp(ent->classname, "key_explosive_charges"))
        return;

    ent->think = NULL;
    ent->nextthink = 0;
    ent->use = Item_TriggeredSpawn;
    ent->svflags |= SVF_NOCLIENT;
    ent->solid = SOLID_NOT;
}

/*
================
droptofloor
================
*/
void droptofloor(edict_t *ent)
{
    trace_t     tr;
    vec3_t      dest;
    float       *v;
    vec3_t      fixed;

    v = tv(-15, -15, -15);
    VectorCopy(v, ent->mins);
    v = tv(15, 15, 15);
    VectorCopy(v, ent->maxs);

    if (ent->model)
        gi.setmodel(ent, ent->model);
    else
        gi.setmodel(ent, ent->item->world_model);
    Q3W_ItemModel(ent);     // Quake III's guns: bigger, or both games' (g_q3weap.c)
    Q1W_ItemModel(ent);     // Quake's guns stand on their origin (g_q1weap.c)
    ent->solid = SOLID_TRIGGER;
    ent->movetype = MOVETYPE_TOSS;
    ent->touch = Touch_Item;

    v = tv(0, 0, -128);
    VectorAdd(ent->s.origin, v, dest);

    // A Quake 1 map collides through its clip hulls, and any box wider than a
    // point is traced as a whole player (hull 1, 56 tall): an item in a low
    // alcove (ctf1's armors) starts "in solid" and would be deleted below.
    // So, in order (g_q1.c):
    //  1. drop the item's centre as a point and stand its box on that;
    //  2. Quake 1's own droptofloor: its item box, 32 wide and 56 tall from
    //     the bottom, may START in solid - only a trace that never leaves solid
    //     (allsolid) or finds no floor in 256 loses the item. That is where
    //     Quake 1 itself puts an item whose centre is buried (e2m5's health),
    //     or one that waits more than 128 above its floor (mg3 dm1's
    //     lightning gun, on a func_bob pillar);
    //  3. the nearest clear point within 32 units, for what Quake 1 would lose.
    if (level.q1map) {
        static const float step[5] = { 0, 16, -16, 32, -32 };
        static const vec3_t q1mins = { -16, -16, 0 }, q1maxs = { 16, 16, 56 };
        vec3_t  start, down;
        int     x, y, z;

        tr = gi.trace(ent->s.origin, vec3_origin, vec3_origin, dest, ent, MASK_SOLID);
        if (!tr.startsolid && tr.fraction < 1 && tr.ent) {
            VectorCopy(tr.endpos, ent->s.origin);
            ent->s.origin[2] -= ent->mins[2];
            goto q1_ground;
        }

        VectorSet(start, ent->s.origin[0], ent->s.origin[1], ent->s.origin[2] + ent->mins[2]);
        VectorSet(down, start[0], start[1], start[2] - 256);
        tr = gi.trace(start, q1mins, q1maxs, down, ent, MASK_SOLID);
        if (!tr.allsolid && tr.fraction < 1 && tr.ent) {
            if (tr.startsolid)
                gi.dprintf("droptofloor: %s at %s starts in solid, dropped to %.0f as Quake 1 does\n",
                           ent->classname, vtos(ent->s.origin), tr.endpos[2] - ent->mins[2]);
            VectorCopy(tr.endpos, ent->s.origin);
            ent->s.origin[2] -= ent->mins[2];
            goto q1_ground;
        }

        for (z = 0; z <= 32; z += 16) {
            for (x = 0; x < 5; x++) {
                for (y = 0; y < 5; y++) {
                    VectorSet(start, ent->s.origin[0] + step[x], ent->s.origin[1] + step[y], ent->s.origin[2] + z);
                    VectorSet(down, start[0], start[1], dest[2]);
                    tr = gi.trace(start, vec3_origin, vec3_origin, down, ent, MASK_SOLID);
                    if (tr.startsolid || tr.fraction == 1 || !tr.ent)
                        continue;
                    gi.dprintf("droptofloor: %s at %s moved off solid to %s\n", ent->classname,
                               vtos(ent->s.origin), vtos(tr.endpos));
                    VectorCopy(tr.endpos, ent->s.origin);
                    ent->s.origin[2] -= ent->mins[2];
                    goto q1_ground;
                }
            }
        }

        // Quake 1 deletes it too ("Bonus item fell out of level")
        gi.dprintf("droptofloor: %s startsolid at %s\n", ent->classname, vtos(ent->s.origin));
        G_FreeEdict(ent);
        return;

q1_ground:
        ent->groundentity = tr.ent;
        ent->groundentity_linkcount = tr.ent->linkcount;
        goto placed;
    }

    tr = gi.trace(ent->s.origin, ent->mins, ent->maxs, dest, ent, MASK_SOLID);
    if (tr.startsolid) {
        // A trigger-spawned item stays hidden until something reveals it, so mappers
        // park it inside scenery on purpose. Deleting it there breaks the map: mgu2m3
        // would lose the yellow key that opens its exit. Leave it where the map put it.
        // (Item_TriggeredSpawn has already cleared the flag when it drops one.)
        if ((ent->spawnflags & ITEM_TRIGGER_SPAWN) || item_triggered_spawning)
            goto placed;

        // Otherwise do what the rerelease does and nudge it out of whatever it is
        // buried in, rather than deleting it. The mask matches the rerelease's
        // G_GetClipMask for an item mid-droptofloor (MASK_SHOT, minus DEADMONSTER,
        // minus MONSTER|PLAYER because solid is SOLID_TRIGGER) == MASK_SOLID, so an
        // item this cannot place is one the rerelease deletes too. mgu5m1 keeps two
        // item_health_small it used to lose this way.
        VectorCopy(ent->s.origin, fixed);
        if (G_FixStuckObject(ent, fixed, MASK_SOLID) != STUCK_NO_GOOD_POSITION) {
            gi.dprintf("droptofloor: fixed stuck %s at %s\n", ent->classname, vtos(ent->s.origin));
            VectorCopy(fixed, ent->s.origin);
            goto placed;
        }

        gi.dprintf("droptofloor: %s startsolid at %s\n", ent->classname, vtos(ent->s.origin));
        G_FreeEdict(ent);
        return;
    }

    VectorCopy(tr.endpos, ent->s.origin);

placed:

    if (ent->team) {
        ent->flags &= ~FL_TEAMSLAVE;
        ent->chain = ent->teamchain;
        ent->teamchain = NULL;

        ent->svflags |= SVF_NOCLIENT;
        ent->solid = SOLID_NOT;
        if (ent == ent->teammaster) {
            ent->nextthink = level.framenum + 1;
            ent->think = DoRespawn;
        }
    }

    if (ent->spawnflags & ITEM_NO_TOUCH) {
        ent->solid = SOLID_BBOX;
        ent->touch = NULL;
        ent->s.effects &= ~EF_ROTATE;
        ent->s.renderfx &= ~RF_GLOW;
    }

    if (ent->spawnflags & ITEM_TRIGGER_SPAWN) {
        ent->svflags |= SVF_NOCLIENT;
        ent->solid = SOLID_NOT;
        ent->use = Use_Item;
    }

    gi.linkentity(ent);
}


/*
===============
PrecacheItem

Precaches all data needed for a given item.
This will be called for each item spawned in a level,
and for each item in each client's inventory.
===============
*/
void PrecacheItem(gitem_t *it)
{
    char    *s, *start;
    char    data[MAX_QPATH];
    int     len;
    gitem_t *ammo;

    if (!it)
        return;

    if (it->pickup_sound)
        gi.soundindex(it->pickup_sound);
    if (it->world_model)
        gi.modelindex(it->world_model);
    if (it->view_model)
        gi.modelindex(it->view_model);
    if (it->icon)
        gi.imageindex(it->icon);

    // parse everything for its ammo
    if (it->ammo && it->ammo[0]) {
        ammo = FindItem(it->ammo);
        if (ammo != it)
            PrecacheItem(ammo);
    }

    // parse the space seperated precache string for other items
    s = it->precaches;
    if (!s || !s[0])
        return;

    while (*s) {
        start = s;
        while (*s && *s != ' ')
            s++;

        len = s - start;
        if (len >= MAX_QPATH || len < 5)
            gi.error("PrecacheItem: %s has bad precache string", it->classname);
        memcpy(data, start, len);
        data[len] = 0;
        if (*s)
            s++;

        // determine type based on extension
        if (!strcmp(data + len - 3, "md2") || !strcmp(data + len - 3, "md3") ||
            !strcmp(data + len - 3, "mdl"))     // Quake's guns' (g_q1weap.c)
            gi.modelindex(data);
        else if (!strcmp(data + len - 3, "sp2"))
            gi.modelindex(data);
        else if (!strcmp(data + len - 3, "wav"))
            gi.soundindex(data);
        if (!strcmp(data + len - 3, "pcx"))
            gi.imageindex(data);
    }
}

/*
===============
G_PrecacheInventoryItems

[Paril-KEX] (rerelease g_spawn.cpp). Precaches every item the players carry.
The comment above always promised this, but nothing did it: PrecacheItem only
ran for items spawned in the map. A weapon brought in from an earlier map, or
carried back to a level being revisited, had its view model registered the
first time it was switched to (ChangeWeapon), and its projectile and sounds
the first time it fired. Each is a new configstring, which the client loads
from disk there and then - the first-switch / first-shot hitch, in every
renderer (Matt, 11-09).

Called once the map's own entities have spawned, so they keep first claim on
the 256-entry sound table (mgu5m2 sits at it), and after a level is read
from a save. Not in deathmatch: inventories start over on every respawn.
===============
*/
void G_PrecacheInventoryItems(void)
{
    int i, j;

    if (deathmatch->value)
        return;

    for (i = 0; i < game.maxclients; i++) {
        const gclient_t *cl = &game.clients[i];

        for (j = 1; j < game.num_items; j++)
            if (cl->pers.inventory[j])
                PrecacheItem(&itemlist[j]);
    }
}

/*
============
SpawnItem

Sets the clipping size and plants the object on the floor.

Items can't be immediately dropped to floor, because they might
be on an entity that hasn't spawned yet.
============
*/
void SpawnItem(edict_t *ent, gitem_t *item)
{
    PrecacheItem(item);

    // Vanilla only ever allowed spawnflags on key_power_cube. The rerelease lets any
    // key be trigger-spawned or made no-touch, and its maps rely on it: mgu2m3 hides
    // key_yellow_key (spawnflags 1) until the data CD is inserted. Keep the warning
    // for genuinely unknown bits.
    // [rerelease] PGM - any item may use TRIGGER_SPAWN (1), NO_TOUCH (2) and
    // TOSS_SPAWN (4); only values from 8 up are invalid (g_items.cpp SpawnItem).
    if (ent->spawnflags) {
        if (item->flags & IT_KEY)
            ent->spawnflags &= (ITEM_TRIGGER_SPAWN | ITEM_NO_TOUCH | ITEM_TOSS_SPAWN);
        if (ent->spawnflags >= ITEM_SPAWNFLAGS_MAX) {
            ent->spawnflags = 0;
            gi.dprintf("%s at %s has invalid spawnflags set\n", ent->classname, vtos(ent->s.origin));
        }
    }

    // some items will be prevented in deathmatch
    if (deathmatch->value) {
        if ((int)dmflags->value & DF_NO_ARMOR) {
            if (item->pickup == Pickup_Armor || item->pickup == Pickup_PowerArmor) {
                G_FreeEdict(ent);
                return;
            }
        }
        if ((int)dmflags->value & DF_NO_ITEMS) {
            if (item->pickup == Pickup_Powerup) {
                G_FreeEdict(ent);
                return;
            }
        }
        if ((int)dmflags->value & DF_NO_HEALTH) {
            if (item->pickup == Pickup_Health || item->pickup == Pickup_Adrenaline || item->pickup == Pickup_AncientHead) {
                G_FreeEdict(ent);
                return;
            }
        }
        if ((int)dmflags->value & DF_INFINITE_AMMO) {
            if ((item->flags == IT_AMMO) || (strcmp(ent->classname, "weapon_bfg") == 0)) {
                G_FreeEdict(ent);
                return;
            }
        }
    }

    // [rerelease] ROGUE - deathmatch-only items: the nuke, the doppleganger and
    // the vengeance / hunter spheres are removed outside deathmatch (rammo2's
    // ammo_nuke, the spheres rogue's maps scatter without skill flags)
    if (!deathmatch->value) {
        if (item->pickup == Pickup_Doppleganger || (item->classname && !strcmp(item->classname, "ammo_nuke")) ||
            item->use == Use_Vengeance || item->use == Use_Hunter) {
            gi.dprintf("%s at %s spawned in non-DM; freeing...\n", ent->classname, vtos(ent->s.origin));
            G_FreeEdict(ent);
            return;
        }
    }

    if (coop->value && (strcmp(ent->classname, "key_power_cube") == 0 || strcmp(ent->classname, "key_explosive_charges") == 0)) {
        ent->spawnflags |= (1 << (8 + level.power_cubes));
        level.power_cubes++;
    }

    // don't let them drop items that stay in a coop game
    if ((coop->value) && (item->flags & IT_STAY_COOP)) {
        item->drop = NULL;
    }

    // CTF's flags and techs: only in a CTF game, and a flag stands rather
    // than falls (g_ctf.c)
    if (item->flags & IT_CTF) {
        if (!G_CTF()) {
            G_FreeEdict(ent);
            return;
        }
        if (item->pickup == CTFPickup_Flag) {
            // Team Arena's games (g_ta.c): the white flag is One Flag's alone,
            // and Overload and Harvester have no flags at all
            if (!CTF_FlagInGame(item)) {
                G_FreeEdict(ent);
                return;
            }
            ent->item = item;
            ent->nextthink = level.framenum + 2;
            ent->think = CTF_FlagSetup;
            ent->s.effects = item->world_model_flags;
            ent->s.renderfx = RF_GLOW;
            return;
        }
    }

    ent->item = item;
    ent->nextthink = level.framenum + 2;    // items start after other solids
    ent->think = droptofloor;
    ent->s.effects = item->world_model_flags;
    ent->s.renderfx = RF_GLOW;
    if (ent->model)
        gi.modelindex(ent->model);

    if (ent->spawnflags & ITEM_TRIGGER_SPAWN)
        SetTriggeredSpawn(ent);
}

//======================================================================

gitem_t itemlist[] = {
    {
        NULL
    },  // leave index 0 alone

    //
    // ARMOR
    //

    /*QUAKED item_armor_body (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_armor_body",
        Pickup_Armor,
        NULL,
        NULL,
        NULL,
        "misc/ar1_pkup.wav",
        "models/items/armor/body/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_bodyarmor",
        /* pickup */    "Body Armor",
        /* width */     3,
        0,
        NULL,
        IT_ARMOR,
        0,
        &bodyarmor_info,
        ARMOR_BODY,
        /* precache */ ""
    },

    /*QUAKED item_armor_combat (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_armor_combat",
        Pickup_Armor,
        NULL,
        NULL,
        NULL,
        "misc/ar1_pkup.wav",
        "models/items/armor/combat/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_combatarmor",
        /* pickup */    "Combat Armor",
        /* width */     3,
        0,
        NULL,
        IT_ARMOR,
        0,
        &combatarmor_info,
        ARMOR_COMBAT,
        /* precache */ ""
    },

    /*QUAKED item_armor_jacket (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_armor_jacket",
        Pickup_Armor,
        NULL,
        NULL,
        NULL,
        "misc/ar1_pkup.wav",
        "models/items/armor/jacket/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_jacketarmor",
        /* pickup */    "Jacket Armor",
        /* width */     3,
        0,
        NULL,
        IT_ARMOR,
        0,
        &jacketarmor_info,
        ARMOR_JACKET,
        /* precache */ ""
    },

    /*QUAKED item_armor_shard (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_armor_shard",
        Pickup_Armor,
        NULL,
        NULL,
        NULL,
        "misc/ar2_pkup.wav",
        "models/items/armor/shard/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_jacketarmor",
        /* pickup */    "Armor Shard",
        /* width */     3,
        0,
        NULL,
        IT_ARMOR,
        0,
        NULL,
        ARMOR_SHARD,
        /* precache */ ""
    },


    /*QUAKED item_power_screen (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_power_screen",
        Pickup_PowerArmor,
        Use_PowerArmor,
        Drop_PowerArmor,
        NULL,
        "misc/ar3_pkup.wav",
        "models/items/armor/screen/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_powerscreen",
        /* pickup */    "Power Screen",
        /* width */     0,
        60,
        NULL,
        IT_ARMOR,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED item_power_shield (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_power_shield",
        Pickup_PowerArmor,
        Use_PowerArmor,
        Drop_PowerArmor,
        NULL,
        "misc/ar3_pkup.wav",
        "models/items/armor/shield/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_powershield",
        /* pickup */    "Power Shield",
        /* width */     0,
        60,
        NULL,
        IT_ARMOR,
        0,
        NULL,
        0,
        /* precache */ "misc/power2.wav misc/power1.wav"
    },


    //
    // WEAPONS
    //

    /* weapon_blaster (.3 .3 1) (-16 -16 -16) (16 16 16)
    always owned, never in the world
    */
    {
        "weapon_blaster",
        NULL,
        Use_Weapon,
        NULL,
        Weapon_Blaster,
        "misc/w_pkup.wav",
        NULL, 0,
        "models/weapons/v_blast/tris.md2",
        /* icon */      "w_blaster",
        /* pickup */    "Blaster",
        0,
        0,
        NULL,
        IT_WEAPON | IT_STAY_COOP,
        WEAP_BLASTER,
        NULL,
        0,
        /* precache */ "weapons/blastf1a.wav misc/lasfly.wav models/objects/laser/tris.md2"
    },

    /*QUAKED weapon_shotgun (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "weapon_shotgun",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Shotgun,
        "misc/w_pkup.wav",
        "models/weapons/g_shotg/tris.md2", EF_ROTATE,
        "models/weapons/v_shotg/tris.md2",
        /* icon */      "w_shotgun",
        /* pickup */    "Shotgun",
        0,
        1,
        "Shells",
        IT_WEAPON | IT_STAY_COOP,
        WEAP_SHOTGUN,
        NULL,
        0,
        /* precache */ "weapons/shotgf1b.wav weapons/shotgr1b.wav"
    },

    /*QUAKED weapon_supershotgun (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "weapon_supershotgun",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_SuperShotgun,
        "misc/w_pkup.wav",
        "models/weapons/g_shotg2/tris.md2", EF_ROTATE,
        "models/weapons/v_shotg2/tris.md2",
        /* icon */      "w_sshotgun",
        /* pickup */    "Super Shotgun",
        0,
        2,
        "Shells",
        IT_WEAPON | IT_STAY_COOP,
        WEAP_SUPERSHOTGUN,
        NULL,
        0,
        /* precache */ "weapons/sshotf1b.wav"
    },

    /*QUAKED weapon_machinegun (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "weapon_machinegun",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Machinegun,
        "misc/w_pkup.wav",
        "models/weapons/g_machn/tris.md2", EF_ROTATE,
        "models/weapons/v_machn/tris.md2",
        /* icon */      "w_machinegun",
        /* pickup */    "Machinegun",
        0,
        1,
        "Bullets",
        IT_WEAPON | IT_STAY_COOP,
        WEAP_MACHINEGUN,
        NULL,
        0,
        /* precache */ "weapons/machgf1b.wav weapons/machgf2b.wav weapons/machgf3b.wav weapons/machgf4b.wav weapons/machgf5b.wav"
    },

    /*QUAKED weapon_chaingun (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "weapon_chaingun",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Chaingun,
        "misc/w_pkup.wav",
        "models/weapons/g_chain/tris.md2", EF_ROTATE,
        "models/weapons/v_chain/tris.md2",
        /* icon */      "w_chaingun",
        /* pickup */    "Chaingun",
        0,
        1,
        "Bullets",
        IT_WEAPON | IT_STAY_COOP,
        WEAP_CHAINGUN,
        NULL,
        0,
        /* precache */ "weapons/chngnu1a.wav weapons/chngnl1a.wav weapons/machgf3b.wav weapons/chngnd1a.wav"
    },

    /*QUAKED ammo_grenades (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "ammo_grenades",
        Pickup_Ammo,
        Use_Weapon,
        Drop_Ammo,
        Weapon_Grenade,
        "misc/am_pkup.wav",
        "models/items/ammo/grenades/medium/tris.md2", 0,
        "models/weapons/v_handgr/tris.md2",
        /* icon */      "a_grenades",
        /* pickup */    "Grenades",
        /* width */     3,
        5,
        "grenades",
        IT_AMMO | IT_WEAPON,
        WEAP_GRENADES,
        NULL,
        AMMO_GRENADES,
        /* precache */ "weapons/hgrent1a.wav weapons/hgrena1b.wav weapons/hgrenc1b.wav weapons/hgrenb1a.wav weapons/hgrenb2a.wav models/objects/grenade2/tris.md2"
    },

    /*QUAKED weapon_grenadelauncher (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "weapon_grenadelauncher",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_GrenadeLauncher,
        "misc/w_pkup.wav",
        "models/weapons/g_launch/tris.md2", EF_ROTATE,
        "models/weapons/v_launch/tris.md2",
        /* icon */      "w_glauncher",
        /* pickup */    "Grenade Launcher",
        0,
        1,
        "Grenades",
        IT_WEAPON | IT_STAY_COOP,
        WEAP_GRENADELAUNCHER,
        NULL,
        0,
        /* precache */ "models/objects/grenade/tris.md2 weapons/grenlf1a.wav weapons/grenlr1b.wav weapons/grenlb1b.wav"
    },

    /*QUAKED weapon_rocketlauncher (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "weapon_rocketlauncher",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_RocketLauncher,
        "misc/w_pkup.wav",
        "models/weapons/g_rocket/tris.md2", EF_ROTATE,
        "models/weapons/v_rocket/tris.md2",
        /* icon */      "w_rlauncher",
        /* pickup */    "Rocket Launcher",
        0,
        1,
        "Rockets",
        IT_WEAPON | IT_STAY_COOP,
        WEAP_ROCKETLAUNCHER,
        NULL,
        0,
        /* precache */ "models/objects/rocket/tris.md2 weapons/rockfly.wav weapons/rocklf1a.wav weapons/rocklr1b.wav models/objects/debris2/tris.md2"
    },

    /*QUAKED weapon_hyperblaster (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "weapon_hyperblaster",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_HyperBlaster,
        "misc/w_pkup.wav",
        "models/weapons/g_hyperb/tris.md2", EF_ROTATE,
        "models/weapons/v_hyperb/tris.md2",
        /* icon */      "w_hyperblaster",
        /* pickup */    "HyperBlaster",
        0,
        1,
        "Cells",
        IT_WEAPON | IT_STAY_COOP,
        WEAP_HYPERBLASTER,
        NULL,
        0,
        /* precache */ "weapons/hyprbu1a.wav weapons/hyprbl1a.wav weapons/hyprbf1a.wav weapons/hyprbd1a.wav misc/lasfly.wav models/objects/laser/tris.md2"
    },

    /*QUAKED weapon_railgun (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "weapon_railgun",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Railgun,
        "misc/w_pkup.wav",
        "models/weapons/g_rail/tris.md2", EF_ROTATE,
        "models/weapons/v_rail/tris.md2",
        /* icon */      "w_railgun",
        /* pickup */    "Railgun",
        0,
        1,
        "Slugs",
        IT_WEAPON | IT_STAY_COOP,
        WEAP_RAILGUN,
        NULL,
        0,
        /* precache */ "weapons/rg_hum.wav"
    },

    /*QUAKED weapon_bfg (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "weapon_bfg",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_BFG,
        "misc/w_pkup.wav",
        "models/weapons/g_bfg/tris.md2", EF_ROTATE,
        "models/weapons/v_bfg/tris.md2",
        /* icon */      "w_bfg",
        /* pickup */    "BFG10K",
        0,
        50,
        "Cells",
        IT_WEAPON | IT_STAY_COOP,
        WEAP_BFG,
        NULL,
        0,
        /* precache */ "sprites/s_bfg1.sp2 sprites/s_bfg2.sp2 sprites/s_bfg3.sp2 weapons/bfg__f1y.wav weapons/bfg__l1a.wav weapons/bfg__x1b.wav weapons/bfg_hum.wav"
    },

	/*QUAKED weapon_flaregun (.3 .3 1) (-16 -16 -16) (16 16 16)*/
	{ 
		"weapon_flaregun", // class name 
		Pickup_Weapon, // Function to use to pickup weapon 
		Use_Weapon,  // Function to use to use weapon 
		Drop_Weapon, // Function to use to drop weapon 
		Weapon_FlareGun, // Function called every frame this weapon is active 
		"misc/w_pkup.wav",// Sound to play when picked up 
		"models/weapons/g_flareg/tris.md2", // Item model for placement on maps 
		EF_ROTATE,//Flags 
		"models/weapons/v_flareg/tris.md3",//Model player sees 
		"w_flareg", //name of item icon in item list (minus .pcx) 
		"Flare Gun", //Item name (ie use flare gun) 
		0, // Count width (for timed things like quad) 
		1, // Ammo per shot 
		"Grenades", // Type of ammo to use 
		IT_WEAPON, // IT_WEAPON, IT_ARMOR, or IT_AMMO 
		WEAP_FLAREGUN,
		NULL, // userinfo? (void*) 
		0, // tag 
		"models/objects/flare/tris.md2" //things to precache 
	},
    //
    // AMMO ITEMS
    //

    /*QUAKED ammo_shells (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "ammo_shells",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "misc/am_pkup.wav",
        "models/items/ammo/shells/medium/tris.md2", 0,
        NULL,
        /* icon */      "a_shells",
        /* pickup */    "Shells",
        /* width */     3,
        10,
        NULL,
        IT_AMMO,
        0,
        NULL,
        AMMO_SHELLS,
        /* precache */ ""
    },

    /*QUAKED ammo_bullets (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "ammo_bullets",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "misc/am_pkup.wav",
        "models/items/ammo/bullets/medium/tris.md2", 0,
        NULL,
        /* icon */      "a_bullets",
        /* pickup */    "Bullets",
        /* width */     3,
        50,
        NULL,
        IT_AMMO,
        0,
        NULL,
        AMMO_BULLETS,
        /* precache */ ""
    },

    /*QUAKED ammo_cells (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "ammo_cells",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "misc/am_pkup.wav",
        "models/items/ammo/cells/medium/tris.md2", 0,
        NULL,
        /* icon */      "a_cells",
        /* pickup */    "Cells",
        /* width */     3,
        50,
        NULL,
        IT_AMMO,
        0,
        NULL,
        AMMO_CELLS,
        /* precache */ ""
    },

    /*QUAKED ammo_rockets (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "ammo_rockets",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "misc/am_pkup.wav",
        "models/items/ammo/rockets/medium/tris.md2", 0,
        NULL,
        /* icon */      "a_rockets",
        /* pickup */    "Rockets",
        /* width */     3,
        5,
        NULL,
        IT_AMMO,
        0,
        NULL,
        AMMO_ROCKETS,
        /* precache */ ""
    },

    /*QUAKED ammo_slugs (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "ammo_slugs",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "misc/am_pkup.wav",
        "models/items/ammo/slugs/medium/tris.md2", 0,
        NULL,
        /* icon */      "a_slugs",
        /* pickup */    "Slugs",
        /* width */     3,
        10,
        NULL,
        IT_AMMO,
        0,
        NULL,
        AMMO_SLUGS,
        /* precache */ ""
    },


    //
    // POWERUP ITEMS
    //
    /*QUAKED item_quad (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_quad",
        Pickup_Powerup,
        Use_Quad,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/quaddama/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_quad",
        /* pickup */    "Quad Damage",
        /* width */     2,
        60,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "items/damage.wav items/damage2.wav items/damage3.wav"
    },

    /*QUAKED item_invulnerability (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_invulnerability",
        Pickup_Powerup,
        Use_Invulnerability,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/invulner/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_invulnerability",
        /* pickup */    "Invulnerability",
        /* width */     2,
        300,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "items/protect.wav items/protect2.wav items/protect4.wav"
    },

    /*QUAKED item_flashlight (.3 .3 1) (-16 -16 -16) (16 16 16)
    The Reckoning's torch. One instance, in xswamp. Toggles FL_FLASHLIGHT,
    which this tree already had from trigger_flashlight; it is not consumed.

    NOTE the world model: models/items/flashlight/ ships an md5 here and NO
    tris.md2, which works because the loader tries <dir>/md5/tris.md5mesh
    first and MD5_LoneSkinInDir resolves the lone skin.png.
    */
    {
        "item_flashlight",
        Pickup_Powerup,
        Use_Flashlight,
        NULL,
        NULL,
        "items/pkup.wav",
        "models/items/flashlight/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_torch",
        /* pickup */    "Flashlight",
        /* width */     2,
        0,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "items/flashlight_on.wav items/flashlight_off.wav"
    },

    /*QUAKED item_silencer (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_silencer",
        Pickup_Powerup,
        Use_Silencer,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/silencer/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_silencer",
        /* pickup */    "Silencer",
        /* width */     2,
        60,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED item_breather (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_breather",
        Pickup_Powerup,
        Use_Breather,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/breather/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_rebreather",
        /* pickup */    "Rebreather",
        /* width */     2,
        60,
        NULL,
        IT_STAY_COOP | IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "items/airout.wav"
    },

    /*QUAKED item_enviro (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_enviro",
        Pickup_Powerup,
        Use_Envirosuit,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/enviro/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_envirosuit",
        /* pickup */    "Environment Suit",
        /* width */     2,
        60,
        NULL,
        IT_STAY_COOP | IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "items/airout.wav"
    },

    /*QUAKED item_ancient_head (.3 .3 1) (-16 -16 -16) (16 16 16)
    Special item that gives +2 to maximum health
    */
    {
        "item_ancient_head",
        Pickup_AncientHead,
        NULL,
        NULL,
        NULL,
        "items/pkup.wav",
        "models/items/c_head/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_fixme",
        /* pickup */    "Ancient Head",
        /* width */     2,
        60,
        NULL,
        0,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED item_adrenaline (.3 .3 1) (-16 -16 -16) (16 16 16)
    gives +1 to maximum health
    */
    {
        "item_adrenaline",
        Pickup_Adrenaline,
        NULL,
        NULL,
        NULL,
        "items/pkup.wav",
        "models/items/adrenal/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_adrenaline",
        /* pickup */    "Adrenaline",
        /* width */     2,
        60,
        NULL,
        0,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED item_bandolier (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_bandolier",
        Pickup_Bandolier,
        NULL,
        NULL,
        NULL,
        "items/pkup.wav",
        "models/items/band/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_bandolier",
        /* pickup */    "Bandolier",
        /* width */     2,
        60,
        NULL,
        0,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED item_pack (.3 .3 1) (-16 -16 -16) (16 16 16)
    */
    {
        "item_pack",
        Pickup_Pack,
        NULL,
        NULL,
        NULL,
        "items/pkup.wav",
        "models/items/pack/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_pack",
        /* pickup */    "Ammo Pack",
        /* width */     2,
        180,
        NULL,
        0,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    //
    // KEYS
    //
    /*QUAKED key_data_cd (0 .5 .8) (-16 -16 -16) (16 16 16)
    key for computer centers
    */
    {
        "key_data_cd",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/keys/data_cd/tris.md2", EF_ROTATE,
        NULL,
        "k_datacd",
        "Data CD",
        2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_power_cube (0 .5 .8) (-16 -16 -16) (16 16 16) TRIGGER_SPAWN NO_TOUCH
    warehouse circuits
    */
    {
        "key_power_cube",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/keys/power/tris.md2", EF_ROTATE,
        NULL,
        "k_powercube",
        "Power Cube",
        2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_pyramid (0 .5 .8) (-16 -16 -16) (16 16 16)
    key for the entrance of jail3
    */
    {
        "key_pyramid",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/keys/pyramid/tris.md2", EF_ROTATE,
        NULL,
        "k_pyramid",
        "Pyramid Key",
        2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_data_spinner (0 .5 .8) (-16 -16 -16) (16 16 16)
    key for the city computer
    */
    {
        "key_data_spinner",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/keys/spinner/tris.md2", EF_ROTATE,
        NULL,
        "k_dataspin",
        "Data Spinner",
        2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_pass (0 .5 .8) (-16 -16 -16) (16 16 16)
    security pass for the security level
    */
    {
        "key_pass",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/keys/pass/tris.md2", EF_ROTATE,
        NULL,
        "k_security",
        "Security Pass",
        2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_blue_key (0 .5 .8) (-16 -16 -16) (16 16 16)
    normal door key - blue
    */
    {
        "key_blue_key",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/keys/key/tris.md2", EF_ROTATE,
        NULL,
        "k_bluekey",
        "Blue Key",
        2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_red_key (0 .5 .8) (-16 -16 -16) (16 16 16)
    normal door key - red
    */
    {
        "key_red_key",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/keys/red_key/tris.md2", EF_ROTATE,
        NULL,
        "k_redkey",
        "Red Key",
        2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_commander_head (0 .5 .8) (-16 -16 -16) (16 16 16)
    tank commander's head
    */
    {
        "key_commander_head",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/monsters/commandr/head/tris.md2", EF_GIB,
        NULL,
        /* icon */      "k_comhead",
        /* pickup */    "Commander's Head",
        /* width */     2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_airstrike_target (0 .5 .8) (-16 -16 -16) (16 16 16)
    tank commander's head
    */
    {
        "key_airstrike_target",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/keys/target/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_airstrike",
        /* pickup */    "Airstrike Marker",
        /* width */     2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_yellow_key (0 .5 .8) (-16 -16 -16) (16 16 16)
    normal door key - yellow. Added for Quake II N64 / rerelease maps; mgu2m3
    gates its exit behind a trigger_key that asks for this classname, so without
    it that level cannot be finished.
    Note: the rerelease world model is models/items/n64/yellow_key/tris.md2, which
    is not shipped here - the stock blue key model stands in. The HUD icon is the
    real one (rerelease/pics/n64/i_yellow_key.tga).
    */
    {
        "key_yellow_key",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/keys/key/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "n64/i_yellow_key",
        /* pickup */    "Yellow Key",
        /* width */     2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_explosive_charges (0 .5 .8) (-16 -16 -16) (16 16 16)
    N64 (q64/orbit, station, complex). orbit's three pickups count down the exit;
    station and complex consume them at trigger_keys. Stacks in single player.
    */
    {
        "key_explosive_charges",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/n64/charge/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "n64/i_charges",
        /* pickup */    "Explosive Charges",
        /* width */     2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_power_core (0 .5 .8) (-16 -16 -16) (16 16 16)
    N64 (q64/process): feeds trigger_key t50, which powers the crate mover.
    */
    {
        "key_power_core",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/n64/power_core/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "k_pyramid",
        /* pickup */    "Power Core",
        /* width */     2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_nuke_container (0 .5 .8) (-16 -16 -16) (16 16 16)
    Ground Zero: spawned by a target_spawner in rammo2, consumed in rammo1.
    */
    {
        "key_nuke_container",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/weapons/g_nuke/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_contain",
        /* pickup */    "Antimatter Pod",
        /* width */     2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED key_nuke (0 .5 .8) (-16 -16 -16) (16 16 16)
    Ground Zero: trigger-spawned in rammo1; the rboss exit trigger_key needs it.
    */
    {
        "key_nuke",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/weapons/g_nuke/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_nuke",
        /* pickup */    "Antimatter Bomb",
        /* width */     2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED ammo_trap (.3 .3 1) (-16 -16 -16) (16 16 16)
    Trap. 4 instances, all in the rerelease's new base maps (industry, outbase,
    badlands, refinery). Both ammo and weapon, like hand grenades: thrown, it
    drags in the nearest living thing, digests it, and leaves a food cube.
    */
    {
        "ammo_trap",
        Pickup_Ammo,
        Use_Weapon,
        Drop_Ammo,
        Weapon_Trap,
        "misc/am_pkup.wav",
        "models/weapons/g_trap/tris.md2", EF_ROTATE,
        "models/weapons/v_trap/tris.md2",
        /* icon */      "a_trap",
        /* pickup */    "Trap",
        /* width */     3,
        1,
        "Trap",
        IT_AMMO | IT_WEAPON,
        0,
        NULL,
        AMMO_TRAP,
        /* precache */ "weapons/trapcock.wav weapons/traploop.wav weapons/trapsuck.wav weapons/trapdown.wav models/weapons/z_trap/tris.md2 models/objects/trapfx/tris.md2"
    },

    /*QUAKED weapon_disintegrator (.3 .3 1) (-16 -16 -16) (16 16 16)
    Disruptor. One instance, in mgu5m3. Fires a homing bolt that latches onto
    whatever was under the crosshair and keeps hurting it for half a second
    through a separate "pain daemon" entity, rather than all at once.
    */
    {
        "weapon_disintegrator",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Disintegrator,
        "misc/w_pkup.wav",
        "models/weapons/g_dist/tris.md2", EF_ROTATE,
        "models/weapons/v_dist/tris.md2",
        /* icon */      "w_disintegrator",
        /* pickup */    "Disruptor",
        0,
        1,
        "Rounds",
        IT_WEAPON,
        WEAP_DISRUPTOR,
        NULL,
        1,
        /* precache */ "models/proj/disintegrator/tris.md2 weapons/disrupt.wav weapons/disint2.wav weapons/disrupthit.wav"
    },

    /*QUAKED ammo_disruptor (.3 .3 1) (-16 -16 -16) (16 16 16)
    Disruptor ammunition. 6 instances, all in mgu5m3.
    */
    {
        "ammo_disruptor",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "misc/am_pkup.wav",
        "models/ammo/am_disr/tris.md2", 0,
        NULL,
        /* icon */      "a_disruptor",
        /* pickup */    "Rounds",
        /* width */     3,
        15,
        NULL,
        IT_AMMO,
        0,
        NULL,
        AMMO_DISRUPTOR,
        /* precache */ ""
    },

    /*QUAKED ammo_tesla (.3 .3 1) (-16 -16 -16) (16 16 16)
    Tesla mine - the "land mines" scattered through the MGU maps. 18 instances
    in scope, 5 of them in mgu5m1. Both ammo and weapon, like hand grenades.
    */
    {
        "ammo_tesla",
        Pickup_Ammo,
        Use_Weapon,
        Drop_Ammo,
        Weapon_Tesla,
        "misc/am_pkup.wav",
        "models/ammo/am_tesl/tris.md2", 0,
        "models/weapons/v_tesla/tris.md2",
        /* icon */      "a_tesla",
        /* pickup */    "Tesla",
        /* width */     3,
        5,
        "Tesla",
        IT_AMMO | IT_WEAPON,
        0,
        NULL,
        AMMO_TESLA,
        /* precache */ "models/weapons/v_tesla2/tris.md2 weapons/teslaopen.wav weapons/hgrenb1a.wav weapons/hgrenb2a.wav models/weapons/g_tesla/tris.md2"
    },

    /*QUAKED ammo_flechettes (.3 .3 1) (-16 -16 -16) (16 16 16)
    Flechettes - the ETF Rifle's ammo. 44 instances across the Ground Zero maps.
    */
    {
        "ammo_flechettes",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "misc/am_pkup.wav",
        "models/ammo/am_flechette/tris.md2", 0,
        NULL,
        /* icon */      "a_flechettes",
        /* pickup */    "Flechettes",
        /* width */     3,
        50,
        NULL,
        IT_AMMO,
        0,
        NULL,
        AMMO_FLECHETTES,
        /* precache */ ""
    },

    /*QUAKED ammo_prox (.3 .3 1) (-16 -16 -16) (16 16 16)
    Prox mines - the Prox Launcher's ammo. 87 instances across Ground Zero.
    */
    {
        "ammo_prox",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "misc/am_pkup.wav",
        "models/ammo/am_prox/tris.md2", 0,
        NULL,
        /* icon */      "a_prox",
        /* pickup */    "Prox",
        /* width */     3,
        5,
        NULL,
        IT_AMMO,
        0,
        NULL,
        AMMO_PROX,
        /* precache */ ""
    },

    /*QUAKED item_compass (.3 .3 1) (-16 -16 -16) (16 16 16)
    Compass (rerelease). Use it and the current objective marker
    (level.current_poi, maintained by target_poi) is drawn on screen, clamped
    to the screen edge when it is behind you.

    Not consumed. The rerelease's breadcrumb trail along a navmesh path is NOT
    ported - see Use_Compass in g_rerelease.c.

    No world model: the rerelease gives it to you rather than placing it, and
    it is on the item wheel instead.
    */
    {
        "item_compass",
        Pickup_Powerup,
        Use_Compass,
        NULL,
        NULL,
        "items/pkup.wav",
        NULL, 0,
        NULL,
        /* icon */      "p_compass",
        /* pickup */    "Compass",
        /* width */     2,
        0,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "misc/help_marker.wav"
    },

    /*QUAKED item_invisibility (.3 .3 1) (-16 -16 -16) (16 16 16)
    Cloak (rogue). 30 seconds of being translucent and untargetable - FindTarget
    refuses to see you at all while it is up. Blinks over the last 3 seconds.

    The rerelease also has a short window after activating, and after firing,
    where a monster CAN still see you (invisibility_fade_time). That is not
    ported; this is rogue's straight on/off behaviour.
    */
    {
        "item_invisibility",
        Pickup_Powerup,
        Use_Invisibility,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/cloaker/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_cloaker",
        /* pickup */    "Cloak",
        /* width */     2,
        300,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "items/protect.wav"
    },

    /*QUAKED item_ir_goggles (.3 .3 1) (-16 -16 -16) (16 16 16)
    Infrared goggles (rogue). 60 seconds of RDF_IRGOGGLES - monsters light up
    through the dark - with a red tint on the view. 6 instances across the
    Ground Zero maps.
    */
    {
        "item_ir_goggles",
        Pickup_Powerup,
        Use_IR,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/goggles/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_ir",
        /* pickup */    "IR Goggles",
        /* width */     2,
        60,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "misc/ir_start.wav"
    },

    /*QUAKED ammo_nuke (.3 .3 1) (-16 -16 -16) (16 16 16)
    A-M Bomb (rogue). Drop it and run: 4 seconds of beeping, 6 of flashing and
    screaming, then 10000 damage inside 512 units, falling off to 1024, through
    walls - followed by a 3 second earthquake. Shootable once it starts
    flashing, and one bomb will set off another.

    It is filed under ammo_* because that is the classname the maps use, but it
    behaves as a usable item, not as ammo for anything.
    */
    {
        "ammo_nuke",
        Pickup_Powerup,
        Use_Nuke,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/weapons/g_nuke/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_nuke",
        /* pickup */    "A-M Bomb",
        /* width */     2,
        180,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "weapons/nukewarn2.wav world/rumble.wav weapons/grenlx1a.wav weapons/hgrenb1a.wav weapons/hgrenb2a.wav items/damage3.wav"
    },

    /*QUAKED item_doppleganger (.3 .3 1) (-16 -16 -16) (16 16 16)
    Doppelganger (rogue). Drops a decoy copy of you; whoever shoots it gets a
    hunter sphere (over 768 units away) or a vengeance sphere (closer) sent
    after them, plus a 160-damage blast.

    DEATHMATCH ONLY, as upstream - Pickup_Doppleganger refuses it in the
    campaign even though two Ground Zero maps place one. See g_rogue_items.c.
    */
    {
        "item_doppleganger",
        Pickup_Doppleganger,
        Use_Doppleganger,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/dopple/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_doppleganger",
        /* pickup */    "Doppleganger",
        /* width */     2,
        90,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "models/objects/dopplebase/tris.md2 models/items/spawngro/tris.md2 medic_commander/monsterspawn1.wav"
    },

    /*QUAKED item_sphere_vengeance (.3 .3 1) (-16 -16 -16) (16 16 16)
    Vengeance sphere (rogue). Orbits your head doing nothing until you drop
    below 25 health, then hunts down whoever did it. See g_sphere.c.
    */
    {
        "item_sphere_vengeance",
        Pickup_Powerup,
        Use_Vengeance,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/vengnce/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_vengeance",
        /* pickup */    "vengeance sphere",
        /* width */     2,
        60,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "spheres/v_idle.wav"
    },

    /*QUAKED item_sphere_hunter (.3 .3 1) (-16 -16 -16) (16 16 16)
    Hunter sphere (rogue). Idles until its owner dies, then vore-balls the
    killer. The rerelease's "Sam Raimi cam" (riding the sphere) is deliberately
    not ported - see the header of g_sphere.c.
    */
    {
        "item_sphere_hunter",
        Pickup_Powerup,
        Use_Hunter,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/hunter/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_hunter",
        /* pickup */    "hunter sphere",
        /* width */     2,
        120,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "spheres/h_idle.wav spheres/h_active.wav spheres/h_lurk.wav"
    },

    /*QUAKED item_sphere_defender (.3 .3 1) (-16 -16 -16) (16 16 16)
    Defender sphere (rogue). Orbits your head and shoots blaster bolts at
    anything that hurts you. 4 instances across the Ground Zero maps.
    */
    {
        "item_sphere_defender",
        Pickup_Powerup,
        Use_Defender,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/defender/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_defender",
        /* pickup */    "defender sphere",
        /* width */     2,
        60,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "spheres/d_idle.wav models/items/shell/tris.md2"
    },

    /*QUAKED weapon_proxlauncher (.3 .3 1) (-16 -16 -16) (16 16 16)
    Prox Launcher (rogue). Lobs proximity mines that stick where they land,
    open, and detonate on anything that walks into a 96-unit field. Mines set
    each other off, so a laid field chain-reacts.

    12 instances across the Ground Zero maps. Outside deathmatch the mines
    ignore players, so you cannot walk into your own field.
    */
    {
        "weapon_proxlauncher",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_ProxLauncher,
        "misc/w_pkup.wav",
        "models/weapons/g_plaunch/tris.md2", EF_ROTATE,
        "models/weapons/v_plaunch/tris.md2",
        /* icon */      "w_proxlaunch",
        /* pickup */    "Prox Launcher",
        0,
        1,
        "Prox",
        IT_WEAPON,
        WEAP_PROXLAUNCHER,
        NULL,
        0,
        /* precache */ "weapons/proxlr1a.wav weapons/proxopen.wav weapons/proxwarn.wav models/weapons/g_prox/tris.md2"
    },

    /*QUAKED weapon_etf_rifle (.3 .3 1) (-16 -16 -16) (16 16 16)
    ETF Rifle (rogue). Fires flechettes at 1150 ups, one per shot.

    Some rogue maps spell this weapon_nailgun; that spelling is resolved onto
    this one item by item_classname_aliases[] in g_spawn.c. Do NOT add a second
    itemlist row for it - see the Plasma Beam comment below for what that costs.
    */
    {
        "weapon_etf_rifle",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_ETF_Rifle,
        "misc/w_pkup.wav",
        "models/weapons/g_etf_rifle/tris.md2", EF_ROTATE,
        "models/weapons/v_etf_rifle/tris.md2",
        /* icon */      "w_etf_rifle",
        /* pickup */    "ETF Rifle",
        0,
        1,
        "Flechettes",
        IT_WEAPON,
        WEAP_ETFRIFLE,
        NULL,
        0,
        /* precache */ "weapons/nail1.wav models/proj/flechette/tris.md2"
    },

    /*QUAKED weapon_plasmabeam (.3 .3 1) (-16 -16 -16) (16 16 16)
    Plasma Beam. Rogue's name for it; the rerelease calls the same gun
    weapon_heatbeam, and the MGU maps use BOTH spellings - mgu5m2 and mguboss
    say plasmabeam, mgu3m2 says heatbeam.

    There USED to be a second itemlist row for weapon_heatbeam. Do not put it
    back. A second row is a different gitem_t, so the player carried the gun
    twice and it appeared twice when cycling weapons. The alternate spelling is
    resolved onto this one item by item_classname_aliases[] in g_spawn.c.
    */
    {
        "weapon_plasmabeam",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Heatbeam,
        "misc/w_pkup.wav",
        "models/weapons/g_beamer/tris.md2", EF_ROTATE,
        "models/weapons/v_beamer/tris.md2",
        /* icon */      "w_heatbeam",
        /* pickup */    "Plasma Beam",
        0,
        2,
        "Cells",
        IT_WEAPON,
        WEAP_PLASMA,
        NULL,
        0,
        /* precache */ "models/weapons/v_beamer2/tris.md2 weapons/bfg__l1a.wav"
    },

    /*QUAKED weapon_chainfist (.3 .3 1) (-16 -16 -16) (16 16 16)
    Chainfist. One instance, in mgu3m2. Melee, no ammo; the damage carries
    DAMAGE_DESTROY_ARMOR so it cuts through armor rather than being soaked by it.
    */
    {
        "weapon_chainfist",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_ChainFist,
        "misc/w_pkup.wav",
        "models/weapons/g_chainf/tris.md2", EF_ROTATE,
        "models/weapons/v_chainf/tris.md2",
        /* icon */      "w_chainfist",
        /* pickup */    "Chainfist",
        0,
        0,
        NULL,
        IT_WEAPON | IT_MELEE,
        WEAP_CHAINFIST,
        NULL,
        1,
        /* precache */ "weapons/sawidle.wav weapons/sawhit.wav weapons/swish.wav weapons/meatht.wav weapons/tink1.wav"
    },

    /*QUAKED item_legacy_head (.3 .3 1) (-16 -16 -16) (16 16 16)
    Gives +5 to maximum health. One instance, in mgu3secret.
    The rerelease world model is models/items/legacyhead/tris.md2, which is not
    shipped here or in either mission pack, so the megahealth head stands in -
    same treatment key_yellow_key gets.
    */
    {
        "item_legacy_head",
        Pickup_LegacyHead,
        NULL,
        NULL,
        NULL,
        "items/pkup.wav",
        "models/items/c_head/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "i_health",
        /* pickup */    "Legacy Head",
        /* width */     3,
        60,
        NULL,
        0,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    /*QUAKED item_double (.3 .3 1) (-16 -16 -16) (16 16 16)
    Double Damage. 12 instances across the MGU maps. Rogue's powerup; the client
    already renders EF_DOUBLE, so only the game side was missing.
    */
    {
        "item_double",
        Pickup_Powerup,
        Use_Double,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/ddamage/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_double",
        /* pickup */    "Double Damage",
        /* width */     2,
        60,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "misc/ddamage1.wav misc/ddamage2.wav misc/ddamage3.wav"
    },

    /*QUAKED item_quadfire (.3 .3 1) (-16 -16 -16) (16 16 16)
    DualFire Damage. Xatrix's powerup: it doubles rate of fire, not damage.
    Reuses EF_QUAD for the visual, as xatrix does - there is no separate effect.
    */
    {
        "item_quadfire",
        Pickup_Powerup,
        Use_QuadFire,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/quadfire/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "p_quadfire",
        /* pickup */    "DualFire Damage",
        /* width */     2,
        60,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "items/quadfire1.wav items/quadfire2.wav items/quadfire3.wav"
    },

    /*QUAKED weapon_boomer (.3 .3 1) (-16 -16 -16) (16 16 16)
    Ionripper. Placed by badlands, industry, refinery and w_treat.
    Xatrix's weapon on xatrix's model; fire_ionripper already exists here from
    the monster_soldier_ripper port, and the client already renders EF_IONRIPPER
    and MZ_IONRIPPER, so only the player-side weapon was missing.
    */
    {
        "weapon_boomer",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Ionripper,
        "misc/w_pkup.wav",
        "models/weapons/g_boom/tris.md2", EF_ROTATE,
        "models/weapons/v_boomer/tris.md2",
        /* icon */      "w_ripper",
        /* pickup */    "Ionripper",
        0,
        2,
        "Cells",
        IT_WEAPON,
        WEAP_BOOMER,
        NULL,
        0,
        /* precache */ "weapons/rg_hum.wav weapons/rippfire.wav models/objects/boomrang/tris.md2"
    },

    /*QUAKED weapon_phalanx (.3 .3 1) (-16 -16 -16) (16 16 16)
    Phalanx particle cannon. Placed by industry, badlands, refinery, outbase
    and mgu1m4. fire_plasma already exists here from the monster_gladb port.
    */
    {
        "weapon_phalanx",
        Pickup_Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Phalanx,
        "misc/w_pkup.wav",
        "models/weapons/g_shotx/tris.md2", EF_ROTATE,
        "models/weapons/v_shotx/tris.md2",
        /* icon */      "w_phallanx",
        /* pickup */    "Phalanx",
        0,
        1,
        "Mag Slug",
        IT_WEAPON,
        WEAP_PHALANX,
        NULL,
        0,
        /* precache */ "weapons/plasshot.wav sprites/s_photon.sp2"
    },

    /*QUAKED ammo_magslug (.3 .3 1) (-16 -16 -16) (16 16 16)
    Phalanx ammunition. 31 instances, the most common missing item in scope.
    */
    {
        "ammo_magslug",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "misc/am_pkup.wav",
        "models/objects/ammo/tris.md2", 0,
        NULL,
        /* icon */      "a_mslugs",
        /* pickup */    "Mag Slug",
        /* width */     3,
        10,
        NULL,
        IT_AMMO,
        0,
        NULL,
        AMMO_MAGSLUG,
        /* precache */ ""
    },

    /*QUAKED key_green_key (0 .5 .8) (-16 -16 -16) (16 16 16)
    normal door key - green. The one hard progression gate in the rerelease's
    new base maps: industry places it and locks its exit behind it.
    */
    {
        "key_green_key",
        Pickup_Key,
        NULL,
        Drop_General,
        NULL,
        "items/pkup.wav",
        "models/items/keys/green_key/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "k_green",
        /* pickup */    "Green Key",
        /* width */     2,
        0,
        NULL,
        IT_STAY_COOP | IT_KEY,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    {
        NULL,
        Pickup_Health,
        NULL,
        NULL,
        NULL,
        "items/pkup.wav",
        NULL, 0,
        NULL,
        /* icon */      "i_health",
        /* pickup */    "Health",
        /* width */     3,
        0,
        NULL,
        0,
        0,
        NULL,
        0,
        /* precache */ "items/s_health.wav items/n_health.wav items/l_health.wav items/m_health.wav"
    },

    //
    // CTF (g_ctf.c): the two flags, the four techs and the hook. Last, so
    // every item before them keeps its index.
    //

    /*QUAKED item_flag_team1 (1 0.2 0) (-16 -16 -24) (16 16 32)
    */
    {
        "item_flag_team1",
        CTFPickup_Flag,
        NULL,
        CTFDrop_Flag,
        NULL,
        "ctf/flagtk.wav",
        "players/male/flag1.md2", EF_FLAG1,
        NULL,
        /* icon */      "i_ctf1",
        /* pickup */    "Red Flag",
        /* width */     2,
        0,
        NULL,
        IT_CTF,
        0,
        NULL,
        0,
        /* precache */ "ctf/flagcap.wav"
    },

    /*QUAKED item_flag_team2 (1 0.2 0) (-16 -16 -24) (16 16 32)
    */
    {
        "item_flag_team2",
        CTFPickup_Flag,
        NULL,
        CTFDrop_Flag,
        NULL,
        "ctf/flagtk.wav",
        "players/male/flag2.md2", EF_FLAG2,
        NULL,
        /* icon */      "i_ctf2",
        /* pickup */    "Blue Flag",
        /* width */     2,
        0,
        NULL,
        IT_CTF,
        0,
        NULL,
        0,
        /* precache */ "ctf/flagcap.wav"
    },

    // Resistance Tech
    {
        "item_tech1",
        CTFPickup_Tech,
        NULL,
        CTFDrop_Tech,
        NULL,
        "items/pkup.wav",
        "models/ctf/resistance/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "tech1",
        /* pickup */    "Disruptor Shield",
        /* width */     2,
        0,
        NULL,
        IT_CTF,
        0,
        NULL,
        0,
        /* precache */ "ctf/tech1.wav"
    },

    // Strength Tech
    {
        "item_tech2",
        CTFPickup_Tech,
        NULL,
        CTFDrop_Tech,
        NULL,
        "items/pkup.wav",
        "models/ctf/strength/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "tech2",
        /* pickup */    "Power Amplifier",
        /* width */     2,
        0,
        NULL,
        IT_CTF,
        0,
        NULL,
        0,
        /* precache */ "ctf/tech2.wav ctf/tech2x.wav"
    },

    // Haste Tech
    {
        "item_tech3",
        CTFPickup_Tech,
        NULL,
        CTFDrop_Tech,
        NULL,
        "items/pkup.wav",
        "models/ctf/haste/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "tech3",
        /* pickup */    "Time Accel",
        /* width */     2,
        0,
        NULL,
        IT_CTF,
        0,
        NULL,
        0,
        /* precache */ "ctf/tech3.wav"
    },

    // Regeneration Tech
    {
        "item_tech4",
        CTFPickup_Tech,
        NULL,
        CTFDrop_Tech,
        NULL,
        "items/pkup.wav",
        "models/ctf/regeneration/tris.md2", EF_ROTATE,
        NULL,
        /* icon */      "tech4",
        /* pickup */    "AutoDoc",
        /* width */     2,
        0,
        NULL,
        IT_CTF,
        0,
        NULL,
        0,
        /* precache */ "ctf/tech4.wav"
    },

    // the grappling hook: everyone has one in CTF (CTF_GivePersistant)
    {
        "weapon_grapple",
        NULL,
        Use_Weapon,
        NULL,
        CTFWeapon_Grapple,
        "misc/w_pkup.wav",
        NULL, 0,
        "models/weapons/grapple/tris.md2",
        /* icon */      "w_grapple",
        /* pickup */    "Grapple",
        0,
        0,
        NULL,
        IT_WEAPON,
        WEAP_GRAPPLE,
        NULL,
        0,
        /* precache */ "weapons/grapple/grfire.wav weapons/grapple/grpull.wav weapons/grapple/grhang.wav weapons/grapple/grreset.wav weapons/grapple/grhit.wav weapons/grapple/grfly.wav"
    },

    //
    // QUAKE III ARENA - placed only by its maps, under their own rules and
    // with their own models and sounds (g_q3.c). Kept at the end of the list
    // so every item before them keeps its index.
    //
    {
        "item_q3_haste",
        Pickup_Q3Powerup,
        NULL,
        NULL,
        NULL,
        "#baseq3/sound/items/haste.wav",
        "models/powerups/instant/haste.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/haste.tga",
        /* pickup */    "Haste",
        /* width */     2,
        30,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "models/powerups/instant/haste_ring.md3 #baseq3/sound/items/wearoff.wav"
    },
    {
        "item_q3_regen",
        Pickup_Q3Powerup,
        NULL,
        NULL,
        NULL,
        "#baseq3/sound/items/regeneration.wav",
        "models/powerups/instant/regen.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/regen.tga",
        /* pickup */    "Regeneration",
        /* width */     2,
        30,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "models/powerups/instant/regen_ring.md3 #baseq3/sound/items/regen.wav #baseq3/sound/items/wearoff.wav"
    },
    {
        "item_q3_flight",
        Pickup_Q3Powerup,
        NULL,
        NULL,
        NULL,
        "#baseq3/sound/items/flight.wav",
        "models/powerups/instant/flight.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/flight.tga",
        /* pickup */    "Flight",
        /* width */     2,
        60,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "models/powerups/instant/flight_ring.md3 #baseq3/sound/items/wearoff.wav"
    },
    {
        "item_q3_battlesuit",
        Pickup_Q3Powerup,
        NULL,
        NULL,
        NULL,
        "#baseq3/sound/items/protect.wav",
        "models/powerups/instant/enviro.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/envirosuit.tga",
        /* pickup */    "Battle Suit",
        /* width */     2,
        30,
        NULL,
        IT_POWERUP,
        0,
        NULL,
        0,
        /* precache */ "models/powerups/instant/enviro_ring.md3 #baseq3/sound/items/protect3.wav #baseq3/sound/items/wearoff.wav"
    },
    {
        "item_q3_medkit",
        Pickup_Q3Holdable,
        Use_Q3Medkit,
        NULL,
        NULL,
        "#baseq3/sound/items/holdable.wav",
        "models/powerups/holdable/medkit.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/medkit.tga",
        /* pickup */    "Medkit",
        /* width */     0,
        0,
        NULL,
        0,
        0,
        NULL,
        0,
        /* precache */ "#baseq3/sound/items/use_medkit.wav"
    },
    {
        "item_q3_teleporter",
        Pickup_Q3Holdable,
        Use_Q3Teleporter,
        NULL,
        NULL,
        "#baseq3/sound/items/holdable.wav",
        "models/powerups/holdable/teleporter.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/teleporter.tga",
        /* pickup */    "Personal Teleporter",
        /* width */     0,
        0,
        NULL,
        0,
        0,
        NULL,
        0,
        /* precache */ "#baseq3/sound/world/telein.wav #baseq3/sound/world/teleout.wav"
    },

    //
    // QUAKE III ARENA'S WEAPONS - the bot match's g_q3_weapons (g_q3weap.c),
    // after everything else so every item before them keeps its index. Where
    // Quake III names a gun as Quake II does ("Rocket Launcher", "BFG10K"),
    // `use` and `give` pick the player's own game's (Q3W_FindItem). Their ammo
    // is Quake II's, apart from the Lightning Gun's and the BFG10K's below.
    //
    {
        "weapon_q3_gauntlet",
        Pickup_Q3Weapon,
        Use_Weapon,
        NULL,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons2/gauntlet/gauntlet.md3", EF_ROTATE,
        "models/weapons2/gauntlet/gauntlet.md3",
        /* icon */      "/icons/iconw_gauntlet.tga",
        /* pickup */    "Gauntlet",
        0,
        0,
        NULL,
        IT_WEAPON | IT_MELEE | IT_Q3,
        WEAP_Q3_GAUNTLET,
        NULL,
        Q3W_GAUNTLET,
        /* precache */ "#baseq3/sound/weapons/melee/fstrun.wav #baseq3/sound/weapons/melee/fstatck.wav"
    },
    {
        "weapon_q3_machinegun",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons2/machinegun/machinegun.md3", EF_ROTATE,
        "models/weapons2/machinegun/machinegun.md3",
        /* icon */      "/icons/iconw_machinegun.tga",
        /* pickup */    "Machinegun",
        0,
        1,
        "Bullets",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_MACHINEGUN,
        NULL,
        Q3W_MACHINEGUN,
        /* precache */ "#baseq3/sound/weapons/machinegun/ric1.wav #baseq3/sound/weapons/machinegun/ric2.wav #baseq3/sound/weapons/machinegun/ric3.wav"
    },
    {
        "weapon_q3_shotgun",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons2/shotgun/shotgun.md3", EF_ROTATE,
        "models/weapons2/shotgun/shotgun.md3",
        /* icon */      "/icons/iconw_shotgun.tga",
        /* pickup */    "Shotgun",
        0,
        1,
        "Shells",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_SHOTGUN,
        NULL,
        Q3W_SHOTGUN,
        /* precache */ ""
    },
    {
        "weapon_q3_grenadelauncher",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons2/grenadel/grenadel.md3", EF_ROTATE,
        "models/weapons2/grenadel/grenadel.md3",
        /* icon */      "/icons/iconw_grenade.tga",
        /* pickup */    "Grenade Launcher",
        0,
        1,
        "Grenades",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_GRENADELAUNCHER,
        NULL,
        Q3W_GRENADE,
        /* precache */ "models/ammo/grenade1.md3 #baseq3/sound/weapons/rocket/rocklx1a.wav"
    },
    {
        "weapon_q3_rocketlauncher",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons2/rocketl/rocketl.md3", EF_ROTATE,
        "models/weapons2/rocketl/rocketl.md3",
        /* icon */      "/icons/iconw_rocket.tga",
        /* pickup */    "Rocket Launcher",
        0,
        1,
        "Rockets",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_ROCKETLAUNCHER,
        NULL,
        Q3W_ROCKET,
        /* precache */ "models/ammo/rocket/rocket.md3 #baseq3/sound/weapons/rocket/rocklx1a.wav"
    },
    {
        "weapon_q3_lightning",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons2/lightning/lightning.md3", EF_ROTATE,
        "models/weapons2/lightning/lightning.md3",
        /* icon */      "/icons/iconw_lightning.tga",
        /* pickup */    "Lightning Gun",
        0,
        1,
        "Lightning",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_LIGHTNING,
        NULL,
        Q3W_LIGHTNING,
        /* precache */ "#baseq3/sound/weapons/lightning/lg_hit.wav #baseq3/sound/weapons/lightning/lg_hit2.wav #baseq3/sound/weapons/lightning/lg_hit3.wav"
    },
    {
        "weapon_q3_railgun",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons2/railgun/railgun.md3", EF_ROTATE,
        "models/weapons2/railgun/railgun.md3",
        /* icon */      "/icons/iconw_railgun.tga",
        /* pickup */    "Railgun",
        0,
        1,
        "Slugs",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_RAILGUN,
        NULL,
        Q3W_RAILGUN,
        /* precache */ "#baseq3/sound/weapons/plasma/plasmx1a.wav"
    },
    {
        "weapon_q3_plasmagun",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons2/plasma/plasma.md3", EF_ROTATE,
        "models/weapons2/plasma/plasma.md3",
        /* icon */      "/icons/iconw_plasma.tga",
        /* pickup */    "Plasma Gun",
        0,
        1,
        "Cells",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_PLASMAGUN,
        NULL,
        Q3W_PLASMA,
        /* precache */ "#baseq3/sound/weapons/plasma/plasmx1a.wav"
    },
    {
        "weapon_q3_bfg",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons2/bfg/bfg.md3", EF_ROTATE,
        "models/weapons2/bfg/bfg.md3",
        /* icon */      "/icons/iconw_bfg.tga",
        /* pickup */    "BFG10K",
        0,
        1,
        "Bfg Ammo",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_BFG,
        NULL,
        Q3W_BFG,
        /* precache */ "sprites/s_bfg1.sp2 #baseq3/sound/weapons/rocket/rocklx1a.wav"
    },
    // Quake II's cells box: Matt's rule, ammo pickups always wear Quake II's models
    {
        "ammo_q3_lightning",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "#baseq3/sound/misc/am_pkup.wav",
        "models/items/ammo/cells/medium/tris.md2", 0,
        NULL,
        /* icon */      "/icons/icona_lightning.tga",
        /* pickup */    "Lightning",
        /* width */     3,
        60,
        NULL,
        IT_AMMO | IT_Q3,
        0,
        NULL,
        AMMO_Q3_LIGHTNING,
        /* precache */ ""
    },
    // Quake III's own box, turning as Quake III's items do: the exception to
    // Matt's rule that ammo pickups wear Quake II's models, since no Quake II
    // pickup is BFG ammo (Matt, 11-19). In a match by player model Quake II's
    // players still see the cells box they get from it (Q3W_ItemModel).
    {
        "ammo_q3_bfg",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "#baseq3/sound/misc/am_pkup.wav",
        "models/powerups/ammo/bfgam.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/icona_bfg.tga",
        /* pickup */    "Bfg Ammo",
        /* width */     3,
        15,
        NULL,
        IT_AMMO | IT_Q3,
        0,
        NULL,
        AMMO_Q3_BFG,
        /* precache */ ""
    },

    // Quake's guns, for a bot match with them (g_q1weap.c, level.q1_weapons).
    // Their names are Quake II's where the guns share one, and Q1W_FindItem
    // picks Quake's for `use` and `give`. Quake places no axe or shotgun, so
    // the axe wears its view model should it ever lie on the floor (it is
    // never dropped), and both shotguns the double barrel's pickup.
    {
        "weapon_q1_axe",
        Pickup_Q1Weapon,
        Use_Weapon,
        NULL,
        Weapon_Q1,
        "#id1/sound/weapons/pkup.wav",
        "id1/id1/progs/v_axe.mdl", EF_ROTATE,
        "id1/id1/progs/v_axe.mdl",
        /* icon */      "/id1/id1/gfx/weapons/ww_axe_1.lmp",
        /* pickup */    "Axe",
        0,
        0,
        NULL,
        IT_WEAPON | IT_MELEE | IT_Q1,
        WEAP_CHAINFIST,
        NULL,
        Q1W_AXE,
        /* precache */ "#id1/sound/weapons/ax1.wav #id1/sound/player/axhit1.wav #id1/sound/player/axhit2.wav"
    },
    {
        "weapon_q1_shotgun",
        Pickup_Q1Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q1,
        "#id1/sound/weapons/pkup.wav",
        "id1/id1/progs/g_shot.mdl", EF_ROTATE,
        "id1/id1/progs/v_shot.mdl",
        /* icon */      "/id1/id1/gfx/weapons/ww_shotgun1_1.lmp",
        /* pickup */    "Shotgun",
        0,
        1,
        "Shells",
        IT_WEAPON | IT_Q1,
        WEAP_SHOTGUN,
        NULL,
        Q1W_SHOTGUN,
        /* precache */ "#id1/sound/weapons/guncock.wav"
    },
    {
        "weapon_q1_supershotgun",
        Pickup_Q1Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q1,
        "#id1/sound/weapons/pkup.wav",
        "id1/id1/progs/g_shot.mdl", EF_ROTATE,
        "id1/id1/progs/v_shot2.mdl",
        /* icon */      "/id1/id1/gfx/weapons/ww_shotgun2_1.lmp",
        /* pickup */    "Super Shotgun",
        0,
        2,
        "Shells",
        IT_WEAPON | IT_Q1,
        WEAP_SUPERSHOTGUN,
        NULL,
        Q1W_SUPERSHOTGUN,
        /* precache */ "#id1/sound/weapons/shotgn2.wav"
    },
    {
        "weapon_q1_nailgun",
        Pickup_Q1Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q1,
        "#id1/sound/weapons/pkup.wav",
        "id1/id1/progs/g_nail.mdl", EF_ROTATE,
        "id1/id1/progs/v_nail.mdl",
        /* icon */      "/id1/id1/gfx/weapons/ww_nail1_1.lmp",
        /* pickup */    "Nailgun",
        0,
        1,
        "Bullets",
        IT_WEAPON | IT_Q1,
        WEAP_MACHINEGUN,
        NULL,
        Q1W_NAILGUN,
        /* precache */ "id1/id1/progs/spike.mdl #id1/sound/weapons/rocket1i.wav"
    },
    {
        "weapon_q1_supernailgun",
        Pickup_Q1Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q1,
        "#id1/sound/weapons/pkup.wav",
        "id1/id1/progs/g_nail2.mdl", EF_ROTATE,
        "id1/id1/progs/v_nail2.mdl",
        /* icon */      "/id1/id1/gfx/weapons/ww_nail2_1.lmp",
        /* pickup */    "Super Nailgun",
        0,
        2,
        "Bullets",
        IT_WEAPON | IT_Q1,
        WEAP_CHAINGUN,
        NULL,
        Q1W_SUPERNAILGUN,
        /* precache */ "id1/id1/progs/s_spike.mdl #id1/sound/weapons/spike2.wav"
    },
    {
        "weapon_q1_grenadelauncher",
        Pickup_Q1Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q1,
        "#id1/sound/weapons/pkup.wav",
        "id1/id1/progs/g_rock.mdl", EF_ROTATE,
        "id1/id1/progs/v_rock.mdl",
        /* icon */      "/id1/id1/gfx/weapons/ww_rocket1_1.lmp",
        /* pickup */    "Grenade Launcher",
        0,
        1,
        "Rockets",
        IT_WEAPON | IT_Q1,
        WEAP_GRENADELAUNCHER,
        NULL,
        Q1W_GRENADE,
        /* precache */ "id1/id1/progs/grenade.mdl #id1/sound/weapons/grenade.wav #id1/sound/weapons/bounce.wav #id1/sound/weapons/r_exp3.wav"
    },
    {
        "weapon_q1_rocketlauncher",
        Pickup_Q1Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q1,
        "#id1/sound/weapons/pkup.wav",
        "id1/id1/progs/g_rock2.mdl", EF_ROTATE,
        "id1/id1/progs/v_rock2.mdl",
        /* icon */      "/id1/id1/gfx/weapons/ww_rocket2_1.lmp",
        /* pickup */    "Rocket Launcher",
        0,
        1,
        "Rockets",
        IT_WEAPON | IT_Q1,
        WEAP_ROCKETLAUNCHER,
        NULL,
        Q1W_ROCKET,
        /* precache */ "id1/id1/progs/missile.mdl #id1/sound/weapons/sgun1.wav #id1/sound/weapons/r_exp3.wav"
    },
    {
        "weapon_q1_lightning",
        Pickup_Q1Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q1,
        "#id1/sound/weapons/pkup.wav",
        "id1/id1/progs/g_light.mdl", EF_ROTATE,
        "id1/id1/progs/v_light.mdl",
        /* icon */      "/id1/id1/gfx/weapons/ww_light_1.lmp",
        /* pickup */    "Thunderbolt",
        0,
        1,
        "Cells",
        IT_WEAPON | IT_Q1,
        WEAP_PLASMA,
        NULL,
        Q1W_LIGHTNING,
        /* precache */ "id1/id1/progs/bolt2.mdl #id1/sound/weapons/lstart.wav #id1/sound/weapons/lhit.wav"
    },

    // Quake III's grappling hook (weapon 10, WP_GRAPPLING_HOOK), with its
    // guns but after Quake's, so no item before it moves: g_q3_grapple hands
    // it out (g_q3weap.c), and the hook itself is the CTF grapple's (g_ctf.c)
    // with Quake III's rules and look. Its shot is Quake III's own missile,
    // the rocket model (cg_weapons.c).
    {
        "weapon_q3_grapple",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons2/grapple/grapple.md3", EF_ROTATE,
        "models/weapons2/grapple/grapple.md3",
        /* icon */      "/icons/iconw_grapple.tga",
        /* pickup */    "Grappling Hook",
        0,
        0,
        NULL,
        IT_WEAPON | IT_Q3,
        WEAP_Q3_GRAPPLE,
        NULL,
        Q3W_GRAPPLE,
        /* precache */ "models/ammo/rocket/rocket.md3 #baseq3/sound/weapons/lightning/lg_hit.wav #baseq3/sound/weapons/lightning/lg_hit2.wav #baseq3/sound/weapons/lightning/lg_hit3.wav"
    },

    //
    // QUAKE III TEAM ARENA - placed by its maps (g_ta.c), with its data only
    // (baseq3/missionpack, fs_quake3_ta). After everything else, so no item
    // before them moves. Its guns are Quake III's kind (g_q3weap.c); its ammo
    // boxes wear Quake II's models, as Quake III's do (Matt's rule) - the
    // flechettes, prox and bullets boxes, which are what a Quake II player
    // takes from them in a match by player model. Its icons are the images
    // its own shaders draw (scripts/gfx.shader icons/iconw_*).
    //
    {
        "weapon_q3_nailgun",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons/nailgun/nailgun.md3", EF_ROTATE,
        "models/weapons/nailgun/nailgun.md3",
        /* icon */      "/icons/nailgun128.tga",
        /* pickup */    "Nailgun",
        0,
        1,
        "Nails",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_NAILGUN,
        NULL,
        Q3W_NAILGUN,
        /* precache */ "models/weaphits/nail.md3 #baseq3/sound/weapons/nailgun/wnalimpd.wav #baseq3/sound/weapons/nailgun/wnalimpl.wav #baseq3/sound/weapons/nailgun/wnalimpm.wav"
    },
    {
        "weapon_q3_proxlauncher",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons/proxmine/proxmine.md3", EF_ROTATE,
        "models/weapons/proxmine/proxmine.md3",
        /* icon */      "/icons/proxmine.tga",
        /* pickup */    "Prox Launcher",
        0,
        1,
        "Proximity Mines",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_PROXLAUNCHER,
        NULL,
        Q3W_PROX,
        /* precache */ "models/weaphits/proxmine.md3 #baseq3/sound/weapons/proxmine/wstbactv.wav #baseq3/sound/weapons/proxmine/wstbimpl.wav #baseq3/sound/weapons/proxmine/wstbimpm.wav #baseq3/sound/weapons/proxmine/wstbimpd.wav #baseq3/sound/weapons/proxmine/wstbtick.wav #baseq3/sound/weapons/proxmine/wstbexpl.wav"
    },
    {
        "weapon_q3_chaingun",
        Pickup_Q3Weapon,
        Use_Weapon,
        Drop_Weapon,
        Weapon_Q3,
        "#baseq3/sound/misc/w_pkup.wav",
        "models/weapons/vulcan/vulcan.md3", EF_ROTATE,
        "models/weapons/vulcan/vulcan.md3",
        /* icon */      "/icons/chaingun128.tga",
        /* pickup */    "Chaingun",
        0,
        1,
        "Chaingun Belt",
        IT_WEAPON | IT_Q3,
        WEAP_Q3_CHAINGUN,
        NULL,
        Q3W_CHAINGUN,
        /* precache */ "#baseq3/sound/weapons/vulcan/wvulimpd.wav #baseq3/sound/weapons/vulcan/wvulimpl.wav #baseq3/sound/weapons/vulcan/wvulimpm.wav"
    },
    {
        "ammo_q3_nails",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "#baseq3/sound/misc/am_pkup.wav",
        "models/ammo/am_flechette/tris.md2", 0,
        NULL,
        /* icon */      "/icons/ammo_nailgun.tga",
        /* pickup */    "Nails",
        /* width */     3,
        20,
        NULL,
        IT_AMMO | IT_Q3,
        0,
        NULL,
        AMMO_Q3_NAILS,
        /* precache */ ""
    },
    {
        "ammo_q3_mines",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "#baseq3/sound/misc/am_pkup.wav",
        "models/ammo/am_prox/tris.md2", 0,
        NULL,
        /* icon */      "/icons/ammo_proxmine.tga",
        /* pickup */    "Proximity Mines",
        /* width */     3,
        10,
        NULL,
        IT_AMMO | IT_Q3,
        0,
        NULL,
        AMMO_Q3_MINES,
        /* precache */ ""
    },
    {
        "ammo_q3_belt",
        Pickup_Ammo,
        NULL,
        Drop_Ammo,
        NULL,
        "#baseq3/sound/misc/am_pkup.wav",
        "models/items/ammo/bullets/medium/tris.md2", 0,
        NULL,
        /* icon */      "/icons/ammo_chaingun.tga",
        /* pickup */    "Chaingun Belt",
        /* width */     3,
        100,
        NULL,
        IT_AMMO | IT_Q3,
        0,
        NULL,
        AMMO_Q3_BELT,
        /* precache */ ""
    },

    // the two holdables, one held at a time with Quake III's (Pickup_Q3Holdable)
    {
        "item_ta_kamikaze",
        Pickup_Q3Holdable,
        Use_TAKamikaze,
        NULL,
        NULL,
        "#baseq3/sound/items/holdable.wav",
        "models/powerups/kamikazi.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/kamikaze.tga",
        /* pickup */    "Kamikaze",
        /* width */     0,
        0,
        NULL,
        0,
        0,
        NULL,
        0,
        /* precache */ "models/weaphits/kamboom2.md3 models/weaphits/kamwave.md3 #baseq3/sound/items/kam_explode.wav #baseq3/sound/items/kam_explode_far.wav #baseq3/sound/items/kam_implode.wav #baseq3/sound/items/kamikazerespawn.wav"
    },
    {
        "item_ta_invulnerability",
        Pickup_Q3Holdable,
        Use_TAInvulnerability,
        NULL,
        NULL,
        "#baseq3/sound/items/holdable.wav",
        "models/powerups/holdable/invulnerability.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/invulnerability.tga",
        /* pickup */    "Invulnerability",
        /* width */     0,
        0,
        NULL,
        0,
        0,
        NULL,
        0,
        /* precache */ "#baseq3/sound/items/invul_activate.wav #baseq3/sound/items/invul_impact_01.wav #baseq3/sound/items/invul_impact_02.wav #baseq3/sound/items/invul_impact_03.wav #baseq3/sound/items/invul_juiced.wav"
    },

    // the persistent powerups: kept until death, one at a time, each map's
    // own for one team or both (TA_PickupPersistent)
    {
        "item_ta_scout",
        TA_PickupPersistent,
        NULL,
        NULL,
        NULL,
        "#baseq3/sound/items/scout.wav",
        "models/powerups/scout.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/scout.tga",
        /* pickup */    "Scout",
        /* width */     0,
        0,
        NULL,
        0 /* not IT_POWERUP: no first-spawn delay (G_SpawnItem) */,
        0,
        NULL,
        0,
        /* precache */ "models/powerups/scout_player.md3 #baseq3/sound/items/cl_scout.wav"
    },
    {
        "item_ta_guard",
        TA_PickupPersistent,
        NULL,
        NULL,
        NULL,
        "#baseq3/sound/items/guard.wav",
        "models/powerups/guard.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/guard.tga",
        /* pickup */    "Guard",
        /* width */     0,
        0,
        NULL,
        0 /* not IT_POWERUP: no first-spawn delay (G_SpawnItem) */,
        0,
        NULL,
        0,
        /* precache */ "models/powerups/guard_player.md3 #baseq3/sound/items/cl_guard.wav"
    },
    {
        "item_ta_doubler",
        TA_PickupPersistent,
        NULL,
        NULL,
        NULL,
        "#baseq3/sound/items/doubler.wav",
        "models/powerups/doubler.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/doubler.tga",
        /* pickup */    "Doubler",
        /* width */     0,
        0,
        NULL,
        0 /* not IT_POWERUP: no first-spawn delay (G_SpawnItem) */,
        0,
        NULL,
        0,
        /* precache */ "models/powerups/doubler_player.md3 #baseq3/sound/items/cl_doubler.wav"
    },
    {
        "item_ta_ammoregen",
        TA_PickupPersistent,
        NULL,
        NULL,
        NULL,
        "#baseq3/sound/items/ammoregen.wav",
        "models/powerups/ammo.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/ammo_regen.tga",
        /* pickup */    "Ammo Regen",
        /* width */     0,
        0,
        NULL,
        0 /* not IT_POWERUP: no first-spawn delay (G_SpawnItem) */,
        0,
        NULL,
        0,
        /* precache */ "models/powerups/ammo_player.md3 #baseq3/sound/items/cl_ammoregen.wav"
    },

    // One Flag CTF's white flag (g_ctf.c), on its stand in the middle
    {
        "item_flag_neutral",
        CTFPickup_Flag,
        NULL,
        CTFDrop_Flag,
        NULL,
        "ctf/flagtk.wav",
        "models/flags/n_flag.md3", 0,
        NULL,
        /* icon */      "/icons/iconf_neutral1.tga",
        /* pickup */    "Neutral Flag",
        /* width */     2,
        0,
        NULL,
        IT_CTF,
        0,
        NULL,
        0,
        /* precache */ "ctf/flagcap.wav"
    },

    // Harvester's skulls, thrown out of the middle obelisk by every death
    // (g_ta.c): a dead red's is a red skull, for blue to take to red's obelisk
    {
        "item_ta_redcube",
        TA_PickupSkull,
        NULL,
        NULL,
        NULL,
        "#baseq3/sound/misc/am_pkup.wav",
        "models/powerups/orb/r_orb.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/skull_red.tga",
        /* pickup */    "Red Cube",
        /* width */     0,
        0,
        NULL,
        IT_CTF,
        0,
        NULL,
        0,
        /* precache */ ""
    },
    {
        "item_ta_bluecube",
        TA_PickupSkull,
        NULL,
        NULL,
        NULL,
        "#baseq3/sound/misc/am_pkup.wav",
        "models/powerups/orb/b_orb.md3", EF_ROTATE,
        NULL,
        /* icon */      "/icons/skull_blue.tga",
        /* pickup */    "Blue Cube",
        /* width */     0,
        0,
        NULL,
        IT_CTF,
        0,
        NULL,
        0,
        /* precache */ ""
    },

    // end of list marker
    {NULL}
};


/*QUAKED item_health (.3 .3 1) (-16 -16 -16) (16 16 16)
*/
void SP_item_health(edict_t *self)
{
    if (deathmatch->value && ((int)dmflags->value & DF_NO_HEALTH)) {
        G_FreeEdict(self);
        return;
    }

    self->model = "models/items/healing/medium/tris.md2";
    self->count = 10;
    SpawnItem(self, FindItem("Health"));
    gi.soundindex("items/n_health.wav");
}

/*QUAKED item_health_small (.3 .3 1) (-16 -16 -16) (16 16 16)
*/
void SP_item_health_small(edict_t *self)
{
    if (deathmatch->value && ((int)dmflags->value & DF_NO_HEALTH)) {
        G_FreeEdict(self);
        return;
    }

    self->model = "models/items/healing/stimpack/tris.md2";
    self->count = 2;
    SpawnItem(self, FindItem("Health"));
    self->style = HEALTH_IGNORE_MAX;
    gi.soundindex("items/s_health.wav");
}

/*QUAKED item_health_large (.3 .3 1) (-16 -16 -16) (16 16 16)
*/
void SP_item_health_large(edict_t *self)
{
    if (deathmatch->value && ((int)dmflags->value & DF_NO_HEALTH)) {
        G_FreeEdict(self);
        return;
    }

    self->model = "models/items/healing/large/tris.md2";
    self->count = 25;
    SpawnItem(self, FindItem("Health"));
    gi.soundindex("items/l_health.wav");
}

/*QUAKED item_health_mega (.3 .3 1) (-16 -16 -16) (16 16 16)
*/
void SP_item_health_mega(edict_t *self)
{
    if (deathmatch->value && ((int)dmflags->value & DF_NO_HEALTH)) {
        G_FreeEdict(self);
        return;
    }

    self->model = "models/items/mega_h/tris.md2";
    self->count = 100;
    SpawnItem(self, FindItem("Health"));
    gi.soundindex("items/m_health.wav");
    self->style = HEALTH_IGNORE_MAX | HEALTH_TIMED;
}


/*
===============
InitWeaponCycle

The rerelease orders both its weapon cycle and its weapon bar by item_id_t
(src/rerelease/g_local.h), a hand-authored order that has nothing to do with
where a gun happens to sit in this tree's itemlist.  Resolve that order once
into itemlist indices: Cmd_WeapNext_f and Cmd_WeapPrev_f walk it in the
rerelease game, and the client's weapon bar draws the same sequence - see
wb_slots[] in src/client/screen.c, which must be kept in step with this.

Anything flagged IT_WEAPON that is not named below is appended in itemlist
order, so a gun added later can never silently fall out of the cycle.
===============
*/
static const char *const rerelease_weapon_order[] = {
    "weapon_blaster",
    "weapon_chainfist",
    "weapon_shotgun",
    "weapon_supershotgun",
    "weapon_machinegun",
    "weapon_etf_rifle",
    "weapon_chaingun",
    "ammo_grenades",
    "ammo_trap",
    "ammo_tesla",
    "weapon_grenadelauncher",
    // the rerelease has no flare gun of its own; it launches a grenade, so it
    // sits with the other grenade weapons
    "weapon_flaregun",
    "weapon_proxlauncher",
    "weapon_rocketlauncher",
    "weapon_hyperblaster",
    "weapon_boomer",
    "weapon_plasmabeam",
    "weapon_railgun",
    "weapon_phalanx",
    "weapon_bfg",
    "weapon_disintegrator",
    // Quake III's, in its own weapon number order (g_q3weap.c)
    "weapon_q3_gauntlet",
    "weapon_q3_machinegun",
    "weapon_q3_shotgun",
    "weapon_q3_grenadelauncher",
    "weapon_q3_rocketlauncher",
    "weapon_q3_lightning",
    "weapon_q3_railgun",
    "weapon_q3_plasmagun",
    "weapon_q3_bfg",
    "weapon_q3_grapple",
    // Team Arena's, after Quake III's (its weapon numbers 11-13)
    "weapon_q3_nailgun",
    "weapon_q3_proxlauncher",
    "weapon_q3_chaingun",
    // Quake's, in its own impulse order (g_q1weap.c)
    "weapon_q1_axe",
    "weapon_q1_shotgun",
    "weapon_q1_supershotgun",
    "weapon_q1_nailgun",
    "weapon_q1_supernailgun",
    "weapon_q1_grenadelauncher",
    "weapon_q1_rocketlauncher",
    "weapon_q1_lightning",
};

int weapon_cycle[MAX_ITEMS];        // itemlist indices, in weapon bar order
int weapon_cycle_pos[MAX_ITEMS];    // itemlist index -> its place, -1 if not a weapon
int weapon_cycle_count;

static void InitWeaponCycle(void)
{
    int     i, j;

    for (i = 0; i < MAX_ITEMS; i++)
        weapon_cycle_pos[i] = -1;
    weapon_cycle_count = 0;

    for (i = 0; i < (int)q_countof(rerelease_weapon_order); i++) {
        for (j = 0; j < game.num_items; j++) {
            if (!itemlist[j].classname)
                continue;   // index 0 is the placeholder row
            if (strcmp(itemlist[j].classname, rerelease_weapon_order[i]))
                continue;
            if (!(itemlist[j].flags & IT_WEAPON))
                break;
            weapon_cycle_pos[j] = weapon_cycle_count;
            weapon_cycle[weapon_cycle_count++] = j;
            break;
        }
    }

    for (j = 0; j < game.num_items; j++) {
        if (!itemlist[j].classname)
            continue;
        if (!(itemlist[j].flags & IT_WEAPON))
            continue;
        if (weapon_cycle_pos[j] >= 0)
            continue;
        gi.dprintf("InitWeaponCycle: %s is missing from rerelease_weapon_order[]\n",
                   itemlist[j].classname);
        weapon_cycle_pos[j] = weapon_cycle_count;
        weapon_cycle[weapon_cycle_count++] = j;
    }
}

void InitItems(void)
{
    game.num_items = sizeof(itemlist) / sizeof(itemlist[0]) - 1;
    InitWeaponCycle();
}



/*
===============
SetItemNames

Called by worldspawn
===============
*/
void SetItemNames(void)
{
    int     i;
    gitem_t *it;

    for (i = 0 ; i < game.num_items ; i++) {
        it = &itemlist[i];
        gi.configstring(CS_ITEMS + i, it->pickup_name);
    }

    jacket_armor_index = ITEM_INDEX(FindItem("Jacket Armor"));
    combat_armor_index = ITEM_INDEX(FindItem("Combat Armor"));
    body_armor_index   = ITEM_INDEX(FindItem("Body Armor"));
    power_screen_index = ITEM_INDEX(FindItem("Power Screen"));
    power_shield_index = ITEM_INDEX(FindItem("Power Shield"));
}
