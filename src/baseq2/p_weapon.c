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
// g_weapon.c

#include "g_local.h"
#include "m_player.h"


static byte     damage_multiplier;
static bool     is_quadfire;
static byte     is_silenced;

// the weapon think running now runs twice (Quake's guns, g_q1weap.c)
bool Weapon_IsQuadfire(void)
{
    return is_quadfire;
}


void weapon_grenade_fire(edict_t *ent, bool held);


/*
=================
WeaponAimFix

Whether a shot fired from an offset muzzle gets re-aimed at whatever the
crosshair is actually on.  The rerelease does this UNCONDITIONALLY - its
P_ProjectSource always traces eye -> 8192 and points the shot at the hit - so
there is no cvar to honour in that game and no menu choice to make.  Outside it
this stays the archived aimfix cvar, default 0, so baseq2 keeps stock Q2RTX's
classic close-range parallax miss.
=================
*/
static bool WeaponAimFix(void)
{
    return M_RereleaseGame() || aimfix->integer;
}

static void P_ProjectSource(edict_t* ent, vec3_t point, vec3_t distance, vec3_t forward, vec3_t right, vec3_t result)
{
    vec3_t  _distance;

    VectorCopy(distance, _distance);
    if (ent->client->pers.hand == LEFT_HANDED)
        _distance[1] *= -1;
    else if (ent->client->pers.hand == CENTER_HANDED)
        _distance[1] = 0;
    G_ProjectSource(point, _distance, forward, right, result);

    // Aim fix from Yamagi Quake 2.
    // Now the projectile hits exactly where the scope is pointing.
    if (WeaponAimFix())
    {
        vec3_t start, end;
        int    mask = MASK_SHOT;

        VectorSet(start, ent->s.origin[0], ent->s.origin[1], ent->s.origin[2] + (float)ent->viewheight);
        VectorMA(start, 8192, forward, end);

        // [rerelease] id keeps corpses out of the convergence trace, so a body
        // on the floor cannot steal the aim point from the wall behind it.
        if (M_RereleaseGame())
            mask &= ~CONTENTS_DEADMONSTER;

        trace_t	tr = gi.trace(start, NULL, NULL, end, ent, mask);
        if (tr.fraction < 1)
        {
            // [rerelease] id: "if the point was a monster & close to us, use raw
            // forward so railgun pierces properly".  Converging on something 20
            // units away swings the shot far enough off axis to miss everything
            // lined up behind it.
            //
            // id tests CONTENTS_MONSTER|CONTENTS_PLAYER.  This tree has no
            // CONTENTS_PLAYER - the 1997 server gives players CONTENTS_MONSTER
            // too - so ask the touched entity directly, which covers both and
            // does not depend on what the box hull reports.
            if (M_RereleaseGame() && tr.ent
                && (tr.ent->client || (tr.ent->svflags & SVF_MONSTER))
                && (tr.fraction * 8192.0f) < 128.0f)
                return;

            VectorSubtract(tr.endpos, result, forward);
            VectorNormalize(forward);
        }
    }
}


/*
===============
PlayerNoise

Each player can have two noise objects associated with it:
a personal noise (jumping, pain, weapon firing), and a weapon
target noise (bullet wall impacts)

Monsters that don't directly see the player can move
to a noise in hopes of seeing the player from there.
===============
*/
void PlayerNoise(edict_t *who, vec3_t where, int type)
{
    edict_t     *noise;

    if (type == PNOISE_WEAPON) {
        if (who->client->silencer_shots) {
            who->client->silencer_shots--;
            return;
        }
    }

    if (deathmatch->value)
        return;

    if (who->flags & FL_NOTARGET)
        return;


    if (!who->mynoise) {
        noise = G_Spawn();
        noise->classname = "player_noise";
        VectorSet(noise->mins, -8, -8, -8);
        VectorSet(noise->maxs, 8, 8, 8);
        noise->owner = who;
        noise->svflags = SVF_NOCLIENT;
        who->mynoise = noise;

        noise = G_Spawn();
        noise->classname = "player_noise";
        VectorSet(noise->mins, -8, -8, -8);
        VectorSet(noise->maxs, 8, 8, 8);
        noise->owner = who;
        noise->svflags = SVF_NOCLIENT;
        who->mynoise2 = noise;
    }

    if (type == PNOISE_SELF || type == PNOISE_WEAPON) {
        noise = who->mynoise;
        level.sound_entity = noise;
        level.sound_entity_framenum = level.framenum;
    } else { // type == PNOISE_IMPACT
        noise = who->mynoise2;
        level.sound2_entity = noise;
        level.sound2_entity_framenum = level.framenum;
    }

    VectorCopy(where, noise->s.origin);
    VectorSubtract(where, noise->maxs, noise->absmin);
    VectorAdd(where, noise->maxs, noise->absmax);
    noise->last_sound_framenum = level.framenum;
    gi.linkentity(noise);
}


/*
=================
G_AutoSwitch

Whether picking up a gun may raise it: the player's cl_autoswitch (userinfo;
the menu's "switch weapon on pickup", Quake III's cg_autoswitch). 0 keeps the
gun in hand; 1, or no key at all (a bot, an older client), lets each game's own
rule decide - Quake II's (only from the blaster in deathmatch), Quake III's
(any gun new to you but the machinegun), Quake's (a better gun). Running out
of ammo still changes guns either way.
=================
*/
bool G_AutoSwitch(edict_t *ent)
{
    char *value;

    if (!ent || !ent->client)
        return false;
    value = Info_ValueForKey(ent->client->pers.userinfo, "cl_autoswitch");
    return !*value || atoi(value) != 0;
}


bool Pickup_Weapon(edict_t *ent, edict_t *other)
{
    int         index;
    gitem_t     *ammo;

    index = ITEM_INDEX(ent->item);

    if ((((int)(dmflags->value) & DF_WEAPONS_STAY) || coop->value)
        && other->client->pers.inventory[index]) {
        if (!(ent->spawnflags & (DROPPED_ITEM | DROPPED_PLAYER_ITEM)))
            return false;   // leave the weapon for others to pickup
    }

    other->client->pers.inventory[index]++;

    if (!(ent->spawnflags & DROPPED_ITEM)) {
        // give them some ammo with it
        ammo = FindItem(ent->item->ammo);
        if ((int)dmflags->value & DF_INFINITE_AMMO)
            Add_Ammo(other, ammo, 1000);
        else
            Add_Ammo(other, ammo, ammo->quantity);

        if (!(ent->spawnflags & DROPPED_PLAYER_ITEM)) {
            if (deathmatch->value) {
                if ((int)(dmflags->value) & DF_WEAPONS_STAY)
                    ent->flags |= FL_RESPAWN;
                else
                    SetRespawn(ent, 30);
            }
            if (coop->value)
                ent->flags |= FL_RESPAWN;
        }
    }

    // (Quake's Ranger keeps a BFG10K and raises it as Quake raises a better
    // gun: g_q1weap.c)
    if (G_AutoSwitch(other) && other->client->pers.weapon != ent->item &&
        (other->client->pers.inventory[index] == 1) &&
        (!deathmatch->value || other->client->pers.weapon == FindItem("blaster") ||
         Q1W_RaiseOnPickup(other, ent->item)))
        other->client->newweapon = ent->item;

    return true;
}


/*
===============
ChangeWeapon

The old weapon has been dropped all the way, so make the new one
current
===============
*/
/*
=================
WeaponSwitchQuick / WeaponSwitchInstant

The rerelease runs the raise and lower animations at 20 Hz instead of 10
(g_quick_weapon_switch, on by default) and can skip them entirely
(g_instant_weapon_switch). Both are gated on the rerelease game: baseq2 is
meant to play like stock Q2RTX, so the cvars do nothing there.
=================
*/
static bool WeaponSwitchQuick(void)
{
    return M_RereleaseGame() && g_quick_weapon_switch && g_quick_weapon_switch->value;
}

static bool WeaponSwitchInstant(void)
{
    return M_RereleaseGame() && g_instant_weapon_switch && g_instant_weapon_switch->value;
}

void ChangeWeapon(edict_t *ent)
{
    int i;

    if (ent->client->grenade_framenum) {
        ent->client->grenade_framenum = level.framenum;
        ent->client->weapon_sound = 0;
        weapon_grenade_fire(ent, false);
        ent->client->grenade_framenum = 0;
    }

    // rerelease weapon-change sound. Only the rerelease pak ships
    // sound/weapons/change.wav, so this cannot be enabled for stock baseq2
    // even if we wanted it. Read before the assignment below, which is what
    // makes "did the weapon actually change" answerable.
    if (M_RereleaseGame() && ent->client->pers.weapon && ent->client->newweapon
        && ent->client->newweapon != ent->client->pers.weapon)
        gi.sound(ent, CHAN_WEAPON, gi.soundindex("weapons/change.wav"), 1, ATTN_NORM, 0);

    // a Quake III gun's hum or whir stops with it (g_q3weap.c)
    if (ent->client->pers.weapon && (ent->client->pers.weapon->flags & IT_Q3))
        ent->client->weapon_sound = 0;

    ent->client->pers.lastweapon = ent->client->pers.weapon;
    ent->client->pers.weapon = ent->client->newweapon;
    ent->client->newweapon = NULL;
    ent->client->machinegun_shots = 0;

    // set visible model
    if (ent->s.modelindex == 255) {
        if (ent->client->pers.weapon)
            i = ((ent->client->pers.weapon->weapmodel & 0xff) << 8);
        else
            i = 0;
        ent->s.skinnum = (ent - g_edicts - 1) | i;
    }

    if (ent->client->pers.weapon && ent->client->pers.weapon->ammo)
        ent->client->ammo_index = ITEM_INDEX(FindItem(ent->client->pers.weapon->ammo));
    else
        ent->client->ammo_index = 0;

    if (!ent->client->pers.weapon) {
        // dead
        ent->client->ps.gunindex = 0;
        return;
    }

    ent->client->weaponstate = WEAPON_ACTIVATING;
    ent->client->ps.gunframe = 0;
    ent->client->ps.gunindex = gi.modelindex(ent->client->pers.weapon->view_model);

    // a Quake III gun is raised on its own clock; a Quake one is up at once
    if (ent->client->pers.weapon->flags & IT_Q3)
        Q3W_WeaponChanged(ent);
    if (ent->client->pers.weapon->flags & IT_Q1)
        Q1W_WeaponChanged(ent);

    ent->client->anim_priority = ANIM_PAIN;
    if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
        ent->s.frame = FRAME_crpain1;
        ent->client->anim_end = FRAME_crpain4;
    } else {
        ent->s.frame = FRAME_pain301;
        ent->client->anim_end = FRAME_pain304;

    }
}

/*
=================
NoAmmoWeaponChange
=================
*/
void NoAmmoWeaponChange(edict_t *ent)
{
    // Quake's Ranger with Quake II's BFG10K, in a bot match by player model:
    // Quake's best gun (g_q1weap.c), not a blaster he doesn't carry
    if (Q1W_NoAmmoChange(ent))
        return;

    if (ent->client->pers.inventory[ITEM_INDEX(FindItem("slugs"))]
        &&  ent->client->pers.inventory[ITEM_INDEX(FindItem("railgun"))]) {
        ent->client->newweapon = FindItem("railgun");
        return;
    }
    if (ent->client->pers.inventory[ITEM_INDEX(FindItem("cells"))]
        &&  ent->client->pers.inventory[ITEM_INDEX(FindItem("hyperblaster"))]) {
        ent->client->newweapon = FindItem("hyperblaster");
        return;
    }
    if (ent->client->pers.inventory[ITEM_INDEX(FindItem("bullets"))]
        &&  ent->client->pers.inventory[ITEM_INDEX(FindItem("chaingun"))]) {
        ent->client->newweapon = FindItem("chaingun");
        return;
    }
    if (ent->client->pers.inventory[ITEM_INDEX(FindItem("bullets"))]
        &&  ent->client->pers.inventory[ITEM_INDEX(FindItem("machinegun"))]) {
        ent->client->newweapon = FindItem("machinegun");
        return;
    }
    if (ent->client->pers.inventory[ITEM_INDEX(FindItem("shells"))] > 1
        &&  ent->client->pers.inventory[ITEM_INDEX(FindItem("super shotgun"))]) {
        ent->client->newweapon = FindItem("super shotgun");
        return;
    }
    if (ent->client->pers.inventory[ITEM_INDEX(FindItem("shells"))]
        &&  ent->client->pers.inventory[ITEM_INDEX(FindItem("shotgun"))]) {
        ent->client->newweapon = FindItem("shotgun");
        return;
    }
    ent->client->newweapon = FindItem("blaster");
}

/*
=================
Think_Weapon

Called by ClientBeginServerFrame and ClientThink
=================
*/
/*
=================
Weapon_LowAmmoWarning

[rerelease] cl_rerelease_hud: the ammo count at which a weapon starts warning,
from the rerelease item table's quantity_warn. Everything not listed warns at 5.
=================
*/
static int Weapon_LowAmmoWarning(const gitem_t *weapon)
{
    static const struct {
        const char  *classname;
        int         warn;
    } warn[] = {
        { "weapon_supershotgun",    10 },
        { "weapon_machinegun",      30 },
        { "weapon_etf_rifle",       30 },
        { "weapon_chaingun",        60 },
        { "weapon_hyperblaster",    30 },
        { "weapon_boomer",          30 },
        { "weapon_plasmabeam",      50 },
        { "weapon_bfg",             50 },
        { "ammo_grenades",          2 },
        { "ammo_trap",              1 },
        { "ammo_tesla",             1 },
    };
    int i;

    for (i = 0; i < q_countof(warn); i++)
        if (!strcmp(weapon->classname, warn[i].classname))
            return warn[i].warn;

    return 5;
}

void Think_Weapon(edict_t *ent)
{
    // if just died, put the weapon away
    if (ent->health < 1) {
        ent->client->newweapon = NULL;
        ChangeWeapon(ent);
    }

    // call active weapon think routine
    if (ent->client->pers.weapon && ent->client->pers.weapon->weaponthink) {
        gitem_t *weapon = ent->client->pers.weapon;
        int     ammo = ent->client->ammo_index;
        int     before = ammo ? ent->client->pers.inventory[ammo] : 0;

        // quad and double do not stack outside deathmatch, matching rogue
        damage_multiplier = 1;
        if (ent->client->quad_framenum > level.framenum)
            damage_multiplier *= 4;
        if (ent->client->double_framenum > level.framenum &&
            (deathmatch->value || damage_multiplier == 1))
            damage_multiplier *= 2;
        damage_multiplier *= TA_DamageScale(ent);   // Team Arena's Doubler
        is_quadfire = (ent->client->quadfire_framenum > level.framenum);
        // CTF's Time Accel: the weapon thinks twice, as the quadfire does
        if (CTF_HasHaste(ent))
            is_quadfire = true;
        // Quake III's Haste: 1.3 times as fast, so every third frame or so
        if (!is_quadfire && Q3_HasteExtraThink(ent))
            is_quadfire = true;
        if (ent->client->silencer_shots)
            is_silenced = MZ_SILENCED;
        else
            is_silenced = 0;
        weapon->weaponthink(ent);

        // [rerelease] the low ammo warning, once, as a shot takes the count
        // down past the weapon's mark. Only this player hears it.
        if (ammo && G_RereleaseHud(ent)) {
            int warn = Weapon_LowAmmoWarning(weapon);

            if (before > warn && ent->client->pers.inventory[ammo] <= warn) {
                gi.WriteByte(svc_stufftext);
                gi.WriteString("play weapons/lowammo.wav\n");
                gi.unicast(ent, true);
            }
        }
    }
}


/*
================
Use_Weapon

Make the weapon ready if there is ammo
================
*/
void Use_Weapon(edict_t *ent, gitem_t *item)
{
    int         ammo_index;
    gitem_t     *ammo_item;

    // see if we're already using it
    if (item == ent->client->pers.weapon)
        return;

    /* A bot match's Quake III guns (g_q3weap.c): a weapon of the other game is
       used like any other, if it is carried. This used to refuse it, which
       left a Quake III player's hand grenades, traps and teslas (Quake II's
       ammo that are weapons too) on the weapon bar with no way to raise them
       (Matt, 2026-11-18: "If you have them you should be able to use them").
       Pickups still hand each player their own game's gun (Q3W_ItemFor), and
       "use <name>" still picks the player's own one where both games have a
       gun of that name (Q3W_FindItem). Holding a Quake II weapon, Q3W_Think
       stands aside and Think_Weapon runs it; ChangeWeapon raises either. */

    if (item->ammo && !g_select_empty->value && !(item->flags & IT_AMMO)) {
        ammo_item = FindItem(item->ammo);
        ammo_index = ITEM_INDEX(ammo_item);

        if (!ent->client->pers.inventory[ammo_index]) {
            gi.cprintf(ent, PRINT_HIGH, "No %s for %s.\n", ammo_item->pickup_name, item->pickup_name);
            return;
        }

        if (ent->client->pers.inventory[ammo_index] < item->quantity) {
            gi.cprintf(ent, PRINT_HIGH, "Not enough %s for %s.\n", ammo_item->pickup_name, item->pickup_name);
            return;
        }
    }

    // change to this weapon when down
    ent->client->newweapon = item;
}



/*
================
Drop_Weapon
================
*/
void Drop_Weapon(edict_t *ent, gitem_t *item)
{
    int     index;

    if ((int)(dmflags->value) & DF_WEAPONS_STAY)
        return;

    index = ITEM_INDEX(item);
    // see if we're already using it
    if (((item == ent->client->pers.weapon) || (item == ent->client->newweapon)) && (ent->client->pers.inventory[index] == 1)) {
        gi.cprintf(ent, PRINT_HIGH, "Can't drop current weapon\n");
        return;
    }

    Drop_Item(ent, item);
    ent->client->pers.inventory[index]--;
}


/*
================
Weapon_Generic

A generic function to handle the basics of weapon thinking
================
*/
#define FRAME_FIRE_FIRST        (FRAME_ACTIVATE_LAST + 1)
#define FRAME_IDLE_FIRST        (FRAME_FIRE_LAST + 1)
#define FRAME_DEACTIVATE_FIRST  (FRAME_IDLE_LAST + 1)

static void Weapon_Generic1(edict_t *ent, int FRAME_ACTIVATE_LAST, int FRAME_FIRE_LAST, int FRAME_IDLE_LAST, int FRAME_DEACTIVATE_LAST, int *pause_frames, int *fire_frames, void (*fire)(edict_t *ent))
{
    int     n;

    if (ent->deadflag || ent->s.modelindex != 255) { // VWep animations screw up corpses
        return;
    }

    if (ent->client->weaponstate == WEAPON_DROPPING) {
        if (ent->client->ps.gunframe == FRAME_DEACTIVATE_LAST) {
            ChangeWeapon(ent);
            return;
        } else if ((FRAME_DEACTIVATE_LAST - ent->client->ps.gunframe) == 4) {
            ent->client->anim_priority = ANIM_REVERSE;
            if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
                ent->s.frame = FRAME_crpain4 + 1;
                ent->client->anim_end = FRAME_crpain1;
            } else {
                ent->s.frame = FRAME_pain304 + 1;
                ent->client->anim_end = FRAME_pain301;

            }
        }

        ent->client->ps.gunframe++;
        return;
    }

    if (ent->client->weaponstate == WEAPON_ACTIVATING) {
        if (ent->client->ps.gunframe == FRAME_ACTIVATE_LAST || WeaponSwitchInstant()) {
            ent->client->weaponstate = WEAPON_READY;
            ent->client->ps.gunframe = FRAME_IDLE_FIRST;
            return;
        }

        ent->client->ps.gunframe++;
        return;
    }

    if ((ent->client->newweapon) && (ent->client->weaponstate != WEAPON_FIRING)) {
        ent->client->weaponstate = WEAPON_DROPPING;

        if (WeaponSwitchInstant()) {
            ChangeWeapon(ent);
            return;
        }

        ent->client->ps.gunframe = FRAME_DEACTIVATE_FIRST;

        if ((FRAME_DEACTIVATE_LAST - FRAME_DEACTIVATE_FIRST) < 4) {
            ent->client->anim_priority = ANIM_REVERSE;
            if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
                ent->s.frame = FRAME_crpain4 + 1;
                ent->client->anim_end = FRAME_crpain1;
            } else {
                ent->s.frame = FRAME_pain304 + 1;
                ent->client->anim_end = FRAME_pain301;

            }
        }
        return;
    }

    if (ent->client->weaponstate == WEAPON_READY) {
        if (((ent->client->latched_buttons | ent->client->buttons) & BUTTON_ATTACK)) {
            ent->client->latched_buttons &= ~BUTTON_ATTACK;
            if ((!ent->client->ammo_index) ||
                (ent->client->pers.inventory[ent->client->ammo_index] >= ent->client->pers.weapon->quantity)) {
                ent->client->ps.gunframe = FRAME_FIRE_FIRST;
                ent->client->weaponstate = WEAPON_FIRING;

                // start the animation
                ent->client->anim_priority = ANIM_ATTACK;
                if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
                    ent->s.frame = FRAME_crattak1 - 1;
                    ent->client->anim_end = FRAME_crattak9;
                } else {
                    ent->s.frame = FRAME_attack1 - 1;
                    ent->client->anim_end = FRAME_attack8;
                }
            } else {
                if (level.framenum >= ent->pain_debounce_framenum) {
                    gi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);
                    ent->pain_debounce_framenum = level.framenum + 1 * BASE_FRAMERATE;
                }
                NoAmmoWeaponChange(ent);
            }
        } else {
            if (ent->client->ps.gunframe == FRAME_IDLE_LAST) {
                ent->client->ps.gunframe = FRAME_IDLE_FIRST;
                return;
            }

            if (pause_frames) {
                for (n = 0; pause_frames[n]; n++) {
                    if (ent->client->ps.gunframe == pause_frames[n]) {
                        if (Q_rand() & 15)
                            return;
                    }
                }
            }

            ent->client->ps.gunframe++;
            return;
        }
    }

    if (ent->client->weaponstate == WEAPON_FIRING) {
        for (n = 0; fire_frames[n]; n++) {
            if (ent->client->ps.gunframe == fire_frames[n]) {
                if (ent->client->quad_framenum > level.framenum)
                    gi.sound(ent, CHAN_ITEM, Q3_QuadFireSound(), 1, ATTN_NORM, 0);

                fire(ent);
                break;
            }
        }

        if (!fire_frames[n])
            ent->client->ps.gunframe++;

        if (ent->client->ps.gunframe == FRAME_IDLE_FIRST + 1)
            ent->client->weaponstate = WEAPON_READY;
    }
}

// DualFire Damage (item_quadfire) simply runs the weapon think a second time
// in the same frame, which is how xatrix implements it. Wrapping it here
// rather than at each call site covers all 13 weapons that route through
// Weapon_Generic; hand-rolled Weapon_Grenade is the one holdout, as in xatrix.
void Weapon_Generic(edict_t *ent, int FRAME_ACTIVATE_LAST, int FRAME_FIRE_LAST, int FRAME_IDLE_LAST, int FRAME_DEACTIVATE_LAST, int *pause_frames, int *fire_frames, void (*fire)(edict_t *ent))
{
    gitem_t *started_with = ent->client->pers.weapon;

    Weapon_Generic1(ent, FRAME_ACTIVATE_LAST, FRAME_FIRE_LAST, FRAME_IDLE_LAST, FRAME_DEACTIVATE_LAST, pause_frames, fire_frames, fire);

    if (is_quadfire) {
        Weapon_Generic1(ent, FRAME_ACTIVATE_LAST, FRAME_FIRE_LAST, FRAME_IDLE_LAST, FRAME_DEACTIVATE_LAST, pause_frames, fire_frames, fire);
        return;
    }

    // Rerelease quick weapon switch. id halves the frame time to 50 ms because
    // their server ticks at 40 Hz; this one ticks at 10, so the equivalent is
    // to step the animation a second time in the same think. Same wall-clock
    // duration, in 2-frame steps rather than 1-frame steps at double rate.
    if (!WeaponSwitchQuick())
        return;

    // If the first step finished the lower animation it called ChangeWeapon,
    // and every FRAME_* constant we were handed belongs to the weapon that has
    // just been put away. Stepping again with them would animate the new
    // weapon against the old one's frame numbers.
    if (ent->client->pers.weapon != started_with)
        return;

    if (ent->client->weaponstate == WEAPON_ACTIVATING
        || ent->client->weaponstate == WEAPON_DROPPING)
        Weapon_Generic1(ent, FRAME_ACTIVATE_LAST, FRAME_FIRE_LAST, FRAME_IDLE_LAST, FRAME_DEACTIVATE_LAST, pause_frames, fire_frames, fire);
}


/*
======================================================================

GRENADE

======================================================================
*/

#define GRENADE_TIMER       3.0f
#define GRENADE_MINSPEED    400
#define GRENADE_MAXSPEED    800

void weapon_grenade_fire(edict_t *ent, bool held)
{
    vec3_t  offset;
    vec3_t  forward, right;
    vec3_t  start;
    int     damage = 125;
    float   timer;
    int     speed;
    float   radius;

    radius = damage + 40;
    damage *= damage_multiplier;

    if (M_RereleaseGame()) {
        vec3_t  angles;

        // [rerelease] id: "kill sideways angle on grenades" and "limit upwards
        // angle so you don't throw behind you".  PITCH is negative looking up,
        // so max() is the upward clamp.
        VectorCopy(ent->client->v_angle, angles);
        if (angles[PITCH] < -62.5f)
            angles[PITCH] = -62.5f;

        VectorSet(offset, 2, 0, ent->viewheight - 14);
        AngleVectors(angles, forward, right, NULL);
    } else {
        VectorSet(offset, 8, 8, ent->viewheight - 8);
        AngleVectors(ent->client->v_angle, forward, right, NULL);
    }
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    timer = (ent->client->grenade_framenum - level.framenum) * FRAMETIME;
    speed = GRENADE_MINSPEED + (GRENADE_TIMER - timer) * ((GRENADE_MAXSPEED - GRENADE_MINSPEED) / GRENADE_TIMER);

    // [rerelease] id clamps the charge, and a grenade let go by a corpse always
    // drops at MINSPEED.  Without the clamp, holding past the fuse keeps
    // scaling the throw past GRENADE_MAXSPEED - the rogue tesla below has
    // carried this same guard since 1998.
    if (M_RereleaseGame()) {
        if (ent->health <= 0)
            speed = GRENADE_MINSPEED;
        else if (speed > GRENADE_MAXSPEED)
            speed = GRENADE_MAXSPEED;
    }

    fire_grenade2(ent, start, forward, damage, speed, timer, radius, held);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index]--;

    ent->client->grenade_framenum = level.framenum + 1.0f * BASE_FRAMERATE;

    if (ent->deadflag || ent->s.modelindex != 255) { // VWep animations screw up corpses
        return;
    }

    if (ent->health <= 0)
        return;

    if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
        ent->client->anim_priority = ANIM_ATTACK;
        ent->s.frame = FRAME_crattak1 - 1;
        ent->client->anim_end = FRAME_crattak3;
    } else {
        ent->client->anim_priority = ANIM_REVERSE;
        ent->s.frame = FRAME_wave08;
        ent->client->anim_end = FRAME_wave01;
    }
}

void Weapon_Grenade(edict_t *ent)
{
    if ((ent->client->newweapon) && (ent->client->weaponstate == WEAPON_READY)) {
        ChangeWeapon(ent);
        return;
    }

    if (ent->client->weaponstate == WEAPON_ACTIVATING) {
        ent->client->weaponstate = WEAPON_READY;
        ent->client->ps.gunframe = 16;
        return;
    }

    if (ent->client->weaponstate == WEAPON_READY) {
        if (((ent->client->latched_buttons | ent->client->buttons) & BUTTON_ATTACK)) {
            ent->client->latched_buttons &= ~BUTTON_ATTACK;
            if (ent->client->pers.inventory[ent->client->ammo_index]) {
                ent->client->ps.gunframe = 1;
                ent->client->weaponstate = WEAPON_FIRING;
                ent->client->grenade_framenum = 0;
            } else {
                if (level.framenum >= ent->pain_debounce_framenum) {
                    gi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);
                    ent->pain_debounce_framenum = level.framenum + 1 * BASE_FRAMERATE;
                }
                NoAmmoWeaponChange(ent);
            }
            return;
        }

        if ((ent->client->ps.gunframe == 29) || (ent->client->ps.gunframe == 34) || (ent->client->ps.gunframe == 39) || (ent->client->ps.gunframe == 48)) {
            if (Q_rand() & 15)
                return;
        }

        if (++ent->client->ps.gunframe > 48)
            ent->client->ps.gunframe = 16;
        return;
    }

    if (ent->client->weaponstate == WEAPON_FIRING) {
        if (ent->client->ps.gunframe == 5)
            gi.sound(ent, CHAN_WEAPON, gi.soundindex("weapons/hgrena1b.wav"), 1, ATTN_NORM, 0);

        if (ent->client->ps.gunframe == 11) {
            if (!ent->client->grenade_framenum) {
                ent->client->grenade_framenum = level.framenum + (GRENADE_TIMER + 0.2f) * BASE_FRAMERATE;
                ent->client->weapon_sound = gi.soundindex("weapons/hgrenc1b.wav");
            } else if (M_RereleaseGame() && !ent->client->grenade_blew_up) {
                // [Update 1] keep the primed hiss going for the whole hold
                ent->client->weapon_sound = gi.soundindex("weapons/hgrenc1b.wav");
            }

            // they waited too long, detonate it in their hand
            if (!ent->client->grenade_blew_up && level.framenum >= ent->client->grenade_framenum) {
                ent->client->weapon_sound = 0;
                weapon_grenade_fire(ent, true);
                ent->client->grenade_blew_up = true;
            }

            if (ent->client->buttons & BUTTON_ATTACK)
                return;

            if (ent->client->grenade_blew_up) {
                if (level.framenum >= ent->client->grenade_framenum) {
                    ent->client->ps.gunframe = 15;
                    ent->client->grenade_blew_up = false;
                } else {
                    return;
                }
            }
        }

        if (ent->client->ps.gunframe == 12) {
            ent->client->weapon_sound = 0;
            weapon_grenade_fire(ent, false);
        }

        if ((ent->client->ps.gunframe == 15) && (level.framenum < ent->client->grenade_framenum))
            return;

        ent->client->ps.gunframe++;

        if (ent->client->ps.gunframe == 16) {
            ent->client->grenade_framenum = 0;
            ent->client->weaponstate = WEAPON_READY;
        }
    }
}

/*
======================================================================

GRENADE LAUNCHER

======================================================================
*/

void weapon_grenadelauncher_fire(edict_t *ent)
{
    vec3_t  offset;
    vec3_t  forward, right;
    vec3_t  start;
    int     damage = 120;
    float   radius;

    radius = damage + 40;
    damage *= damage_multiplier;

    if (M_RereleaseGame()) {
        vec3_t  angles;

        // [rerelease] same two changes as the hand grenade: centre line, and a
        // 62.5 degree cap on how far up the launcher can be aimed.
        VectorCopy(ent->client->v_angle, angles);
        if (angles[PITCH] < -62.5f)
            angles[PITCH] = -62.5f;

        VectorSet(offset, 8, 0, ent->viewheight - 8);
        AngleVectors(angles, forward, right, NULL);
    } else {
        VectorSet(offset, 8, 8, ent->viewheight - 8);
        AngleVectors(ent->client->v_angle, forward, right, NULL);
    }
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    VectorScale(forward, -2, ent->client->kick_origin);
    ent->client->kick_angles[0] = -1;

    fire_grenade(ent, start, forward, damage, 600, 2.5f, radius);

    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte(MZ_GRENADE | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    ent->client->ps.gunframe++;

    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index]--;
}

void Weapon_GrenadeLauncher(edict_t *ent)
{
    static int  pause_frames[]  = {34, 51, 59, 0};
    static int  fire_frames[]   = {6, 0};

    Weapon_Generic(ent, 5, 16, 59, 64, pause_frames, fire_frames, weapon_grenadelauncher_fire);
}

/*
======================================================================

ROCKET

======================================================================
*/

void Weapon_RocketLauncher_Fire(edict_t *ent)
{
    vec3_t  offset, start;
    vec3_t  forward, right;
    int     damage;
    float   damage_radius;
    int     radius_damage;

    damage = 100 + (int)(random() * 20.0f);
    radius_damage = 120;
    damage_radius = 120;
    damage *= damage_multiplier;
    radius_damage *= damage_multiplier;

    AngleVectors(ent->client->v_angle, forward, right, NULL);

    VectorScale(forward, -2, ent->client->kick_origin);
    ent->client->kick_angles[0] = -1;

    VectorSet(offset, 8, 8, ent->viewheight - 8);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);
    fire_rocket(ent, start, forward, damage, 650, damage_radius, radius_damage);

    // send muzzle flash
    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte(MZ_ROCKET | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    ent->client->ps.gunframe++;

    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index]--;
}

void Weapon_RocketLauncher(edict_t *ent)
{
    static int  pause_frames[]  = {25, 33, 42, 50, 0};
    static int  fire_frames[]   = {5, 0};

    Weapon_Generic(ent, 4, 12, 50, 54, pause_frames, fire_frames, Weapon_RocketLauncher_Fire);
}


/*
======================================================================

BLASTER / HYPERBLASTER

======================================================================
*/

void Blaster_Fire(edict_t *ent, const vec3_t g_offset, int damage, bool hyper, int effect)
{
    vec3_t  forward, right;
    vec3_t  start;
    vec3_t  offset;

    damage *= damage_multiplier;
    AngleVectors(ent->client->v_angle, forward, right, NULL);
    VectorSet(offset, 24, 8, ent->viewheight - 8);
    VectorAdd(offset, g_offset, offset);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    VectorScale(forward, -2, ent->client->kick_origin);
    ent->client->kick_angles[0] = -1;

    // [rerelease] id: "let the regular blaster projectiles travel a bit faster
    // because it is a completely useless gun".  The hyperblaster keeps 1000.
    if (M_RereleaseGame() && !hyper)
        fire_blaster(ent, start, forward, damage, 1500, effect, hyper);
    else
        fire_blaster(ent, start, forward, damage, 1000, effect, hyper);

    // send muzzle flash
    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    if (hyper)
        gi.WriteByte(MZ_HYPERBLASTER | is_silenced);
    else
        gi.WriteByte(MZ_BLASTER | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    PlayerNoise(ent, start, PNOISE_WEAPON);
}




void Weapon_Blaster_Fire(edict_t *ent)
{
    int     damage;

    // [rerelease] id: "give the blaster 15 across the board instead of just in
    // dm".  The classic SP blaster does 10.
    if (M_RereleaseGame() || deathmatch->value)
        damage = 15;
    else
        damage = 10;
    Blaster_Fire(ent, vec3_origin, damage, false, EF_BLASTER);
    ent->client->ps.gunframe++;
}

void Weapon_Blaster(edict_t *ent)
{
    static int  pause_frames[]  = {19, 32, 0};
    static int  fire_frames[]   = {5, 0};

    Weapon_Generic(ent, 4, 8, 52, 55, pause_frames, fire_frames, Weapon_Blaster_Fire);
}


void Weapon_HyperBlaster_Fire(edict_t *ent)
{
    float   rotation;
    vec3_t  offset;
    int     effect;
    int     damage;

    ent->client->weapon_sound = gi.soundindex("weapons/hyprbl1a.wav");

    if (!(ent->client->buttons & BUTTON_ATTACK)) {
        ent->client->ps.gunframe++;
    } else {
        if (! ent->client->pers.inventory[ent->client->ammo_index]) {
            if (level.framenum >= ent->pain_debounce_framenum) {
                gi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);
                ent->pain_debounce_framenum = level.framenum + 1 * BASE_FRAMERATE;
            }
            NoAmmoWeaponChange(ent);
        } else {
            rotation = (ent->client->ps.gunframe - 5) * (M_PI / 3);
            offset[0] = -4 * sin(rotation);
            offset[1] = 0;
            offset[2] = 4 * cos(rotation);

            if ((ent->client->ps.gunframe == 6) || (ent->client->ps.gunframe == 9))
                effect = EF_HYPERBLASTER;
            else
                effect = 0;
            if (deathmatch->value)
                damage = 15;
            else
                damage = 20;
            Blaster_Fire(ent, offset, damage, true, effect);
            if (!((int)dmflags->value & DF_INFINITE_AMMO))
                ent->client->pers.inventory[ent->client->ammo_index]--;

            ent->client->anim_priority = ANIM_ATTACK;
            if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
                ent->s.frame = FRAME_crattak1 - 1;
                ent->client->anim_end = FRAME_crattak9;
            } else {
                ent->s.frame = FRAME_attack1 - 1;
                ent->client->anim_end = FRAME_attack8;
            }
        }

        ent->client->ps.gunframe++;
        if (ent->client->ps.gunframe == 12 && ent->client->pers.inventory[ent->client->ammo_index])
            ent->client->ps.gunframe = 6;
    }

    if (ent->client->ps.gunframe == 12) {
        gi.sound(ent, CHAN_AUTO, gi.soundindex("weapons/hyprbd1a.wav"), 1, ATTN_NORM, 0);
        ent->client->weapon_sound = 0;
    }

}

void Weapon_HyperBlaster(edict_t *ent)
{
    static int  pause_frames[]  = {0};
    static int  fire_frames[]   = {6, 7, 8, 9, 10, 11, 0};

    Weapon_Generic(ent, 5, 20, 49, 53, pause_frames, fire_frames, Weapon_HyperBlaster_Fire);
}

/*
======================================================================

MACHINEGUN / CHAINGUN

======================================================================
*/

void Machinegun_Fire(edict_t *ent)
{
    int i;
    vec3_t      start;
    vec3_t      forward, right;
    vec3_t      angles;
    int         damage = 8;
    int         kick = 2;
    vec3_t      offset;

    if (!(ent->client->buttons & BUTTON_ATTACK)) {
        ent->client->machinegun_shots = 0;
        ent->client->ps.gunframe++;
        return;
    }

    if (ent->client->ps.gunframe == 5)
        ent->client->ps.gunframe = 4;
    else
        ent->client->ps.gunframe = 5;

    if (ent->client->pers.inventory[ent->client->ammo_index] < 1) {
        ent->client->ps.gunframe = 6;
        if (level.framenum >= ent->pain_debounce_framenum) {
            gi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);
            ent->pain_debounce_framenum = level.framenum + 1 * BASE_FRAMERATE;
        }
        NoAmmoWeaponChange(ent);
        return;
    }

    damage *= damage_multiplier;
    kick *= damage_multiplier;

    for (i = 1 ; i < 3 ; i++) {
        ent->client->kick_origin[i] = crandom() * 0.35f;
        ent->client->kick_angles[i] = crandom() * 0.7f;
    }
    ent->client->kick_origin[0] = crandom() * 0.35f;

    // [rerelease] id COMMENTED OUT the climbing recoil - "disabled as this is a
    // bit hard to do with high tickrate, but it also just sucks in general" -
    // leaving pitch on the same +/-0.7 random jitter as the other two axes.
    // This is not cosmetic here: the shot is aimed along v_angle + kick_angles,
    // so the 1997 ramp walks the actual aim up to 13.5 degrees off target over
    // nine shots, and only in single player.
    if (M_RereleaseGame()) {
        ent->client->kick_angles[0] = crandom() * 0.7f;
    } else {
        ent->client->kick_angles[0] = ent->client->machinegun_shots * -1.5f;

        // raise the gun as it is firing
        if (!deathmatch->value) {
            ent->client->machinegun_shots++;
            if (ent->client->machinegun_shots > 9)
                ent->client->machinegun_shots = 9;
        }
    }

    // get start / end positions
    //
    // [rerelease] id aims along the RAW v_angle and keeps the kick on the view
    // only (its kick goes through P_AddWeaponKick).  Folding kick_angles into
    // the aim is the 1997 behaviour that made the ramp above bite.
    if (M_RereleaseGame())
        VectorCopy(ent->client->v_angle, angles);
    else
        VectorAdd(ent->client->v_angle, ent->client->kick_angles, angles);
    AngleVectors(angles, forward, right, NULL);
    // [rerelease] "Paril: kill sideways angle on hitscan" - id fires the
    // hitscan weapons from the centre line, not 8 units off to the hand side.
    VectorSet(offset, 0, M_RereleaseGame() ? 0 : 8, ent->viewheight - 8);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);
    fire_bullet(ent, start, forward, damage, kick, DEFAULT_BULLET_HSPREAD, DEFAULT_BULLET_VSPREAD, MOD_MACHINEGUN);

    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte(MZ_MACHINEGUN | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index]--;

    ent->client->anim_priority = ANIM_ATTACK;
    if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
        ent->s.frame = FRAME_crattak1 - (int)(random() + 0.25f);
        ent->client->anim_end = FRAME_crattak9;
    } else {
        ent->s.frame = FRAME_attack1 - (int)(random() + 0.25f);
        ent->client->anim_end = FRAME_attack8;
    }
}

void Weapon_Machinegun(edict_t *ent)
{
    static int  pause_frames[]  = {23, 45, 0};
    static int  fire_frames[]   = {4, 5, 0};

    Weapon_Generic(ent, 3, 5, 45, 49, pause_frames, fire_frames, Machinegun_Fire);
}

void Chaingun_Fire(edict_t *ent)
{
    int         i;
    int         shots;
    vec3_t      start;
    vec3_t      forward, right, up;
    float       r, u;
    vec3_t      offset;
    int         damage;
    int         kick = 2;

    if (deathmatch->value)
        damage = 6;
    else
        damage = 8;

    if (ent->client->ps.gunframe == 5)
        gi.sound(ent, CHAN_AUTO, gi.soundindex("weapons/chngnu1a.wav"), 1, ATTN_IDLE, 0);

    if ((ent->client->ps.gunframe == 14) && !(ent->client->buttons & BUTTON_ATTACK)) {
        ent->client->ps.gunframe = 32;
        ent->client->weapon_sound = 0;
        return;
    } else if ((ent->client->ps.gunframe == 21) && (ent->client->buttons & BUTTON_ATTACK)
               && ent->client->pers.inventory[ent->client->ammo_index]) {
        ent->client->ps.gunframe = 15;
    } else {
        ent->client->ps.gunframe++;
    }

    if (ent->client->ps.gunframe == 22) {
        ent->client->weapon_sound = 0;
        gi.sound(ent, CHAN_AUTO, gi.soundindex("weapons/chngnd1a.wav"), 1, ATTN_IDLE, 0);
    } else {
        ent->client->weapon_sound = gi.soundindex("weapons/chngnl1a.wav");
    }

    ent->client->anim_priority = ANIM_ATTACK;
    if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
        ent->s.frame = FRAME_crattak1 - (ent->client->ps.gunframe & 1);
        ent->client->anim_end = FRAME_crattak9;
    } else {
        ent->s.frame = FRAME_attack1 - (ent->client->ps.gunframe & 1);
        ent->client->anim_end = FRAME_attack8;
    }

    if (ent->client->ps.gunframe <= 9)
        shots = 1;
    else if (ent->client->ps.gunframe <= 14) {
        if (ent->client->buttons & BUTTON_ATTACK)
            shots = 2;
        else
            shots = 1;
    } else
        shots = 3;

    if (ent->client->pers.inventory[ent->client->ammo_index] < shots)
        shots = ent->client->pers.inventory[ent->client->ammo_index];

    if (!shots) {
        if (level.framenum >= ent->pain_debounce_framenum) {
            gi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);
            ent->pain_debounce_framenum = level.framenum + 1 * BASE_FRAMERATE;
        }
        NoAmmoWeaponChange(ent);
        return;
    }

    damage *= damage_multiplier;
    kick *= damage_multiplier;

    for (i = 0 ; i < 3 ; i++) {
        ent->client->kick_origin[i] = crandom() * 0.35f;
        ent->client->kick_angles[i] = crandom() * 0.7f;
    }

    for (i = 0 ; i < shots ; i++) {
        // get start / end positions
        AngleVectors(ent->client->v_angle, forward, right, up);
        r = 7 + crandom() * 4;
        u = crandom() * 4;
        VectorSet(offset, 0, r, u + ent->viewheight - 8);
        P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

        fire_bullet(ent, start, forward, damage, kick, DEFAULT_BULLET_HSPREAD, DEFAULT_BULLET_VSPREAD, MOD_CHAINGUN);
    }

    // send muzzle flash
    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte((MZ_CHAINGUN1 + shots - 1) | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index] -= shots;
}


void Weapon_Chaingun(edict_t *ent)
{
    static int  pause_frames[]  = {38, 43, 51, 61, 0};
    static int  fire_frames[]   = {5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 0};

    Weapon_Generic(ent, 4, 31, 61, 64, pause_frames, fire_frames, Chaingun_Fire);
}


/*
======================================================================

SHOTGUN / SUPERSHOTGUN

======================================================================
*/

void weapon_shotgun_fire(edict_t *ent)
{
    vec3_t      start;
    vec3_t      forward, right;
    vec3_t      offset;
    int         damage = 4;
    int         kick = 8;

    if (ent->client->ps.gunframe == 9) {
        ent->client->ps.gunframe++;
        return;
    }

    AngleVectors(ent->client->v_angle, forward, right, NULL);

    VectorScale(forward, -2, ent->client->kick_origin);
    ent->client->kick_angles[0] = -2;

    // [rerelease] "Paril: kill sideways angle on hitscan"
    VectorSet(offset, 0, M_RereleaseGame() ? 0 : 8,  ent->viewheight - 8);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    damage *= damage_multiplier;
    kick *= damage_multiplier;

    if (deathmatch->value)
        fire_shotgun(ent, start, forward, damage, kick, 500, 500, DEFAULT_DEATHMATCH_SHOTGUN_COUNT, MOD_SHOTGUN);
    else
        fire_shotgun(ent, start, forward, damage, kick, 500, 500, DEFAULT_SHOTGUN_COUNT, MOD_SHOTGUN);

    // send muzzle flash
    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte(MZ_SHOTGUN | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    ent->client->ps.gunframe++;
    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index]--;
}

void Weapon_Shotgun(edict_t *ent)
{
    static int  pause_frames[]  = {22, 28, 34, 0};
    static int  fire_frames[]   = {8, 9, 0};

    Weapon_Generic(ent, 7, 18, 36, 39, pause_frames, fire_frames, weapon_shotgun_fire);
}


void weapon_supershotgun_fire(edict_t *ent)
{
    vec3_t      start;
    vec3_t      forward, right;
    vec3_t      offset;
    vec3_t      v;
    int         damage = 6;
    int         kick = 12;

    AngleVectors(ent->client->v_angle, forward, right, NULL);

    VectorScale(forward, -2, ent->client->kick_origin);
    ent->client->kick_angles[0] = -2;

    // [rerelease] "Paril: kill sideways angle on hitscan"
    VectorSet(offset, 0, M_RereleaseGame() ? 0 : 8,  ent->viewheight - 8);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    damage *= damage_multiplier;
    kick *= damage_multiplier;

    v[PITCH] = ent->client->v_angle[PITCH];
    v[YAW]   = ent->client->v_angle[YAW] - 5;
    v[ROLL]  = ent->client->v_angle[ROLL];
    AngleVectors(v, forward, NULL, NULL);

    if (WeaponAimFix())
    {
        AngleVectors(v, forward, right, NULL);

        VectorScale(forward, -2, ent->client->kick_origin);
        ent->client->kick_angles[0] = -2;

        VectorSet(offset, 0, M_RereleaseGame() ? 0 : 8, ent->viewheight - 8);
        P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);
    }

    fire_shotgun(ent, start, forward, damage, kick, DEFAULT_SHOTGUN_HSPREAD, DEFAULT_SHOTGUN_VSPREAD, DEFAULT_SSHOTGUN_COUNT / 2, MOD_SSHOTGUN);
    v[YAW]   = ent->client->v_angle[YAW] + 5;
    AngleVectors(v, forward, NULL, NULL);

    if (WeaponAimFix())
    {
        AngleVectors(v, forward, right, NULL);

        VectorScale(forward, -2, ent->client->kick_origin);
        ent->client->kick_angles[0] = -2;

        VectorSet(offset, 0, M_RereleaseGame() ? 0 : 8, ent->viewheight - 8);
        P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);
    }

    fire_shotgun(ent, start, forward, damage, kick, DEFAULT_SHOTGUN_HSPREAD, DEFAULT_SHOTGUN_VSPREAD, DEFAULT_SSHOTGUN_COUNT / 2, MOD_SSHOTGUN);

    // send muzzle flash
    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte(MZ_SSHOTGUN | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    ent->client->ps.gunframe++;
    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index] -= 2;
}

void Weapon_SuperShotgun(edict_t *ent)
{
    static int  pause_frames[]  = {29, 42, 57, 0};
    static int  fire_frames[]   = {7, 0};

    Weapon_Generic(ent, 6, 17, 57, 61, pause_frames, fire_frames, weapon_supershotgun_fire);
}



/*
======================================================================

RAILGUN

======================================================================
*/

void weapon_railgun_fire(edict_t *ent)
{
    vec3_t      start;
    vec3_t      forward, right;
    vec3_t      offset;
    int         damage;
    int         kick;

    // [rerelease] the initial drop deleted the SP/DM split and used 100/200
    // everywhere; Update 1 put the split back with 125/225 for the campaign.
    if (deathmatch->value) {
        // normal damage is too extreme in dm
        damage = 100;
        kick = 200;
    } else if (M_RereleaseGame()) {
        damage = 125;
        kick = 225;
    } else {
        damage = 150;
        kick = 250;
    }

    damage *= damage_multiplier;
    kick *= damage_multiplier;

    AngleVectors(ent->client->v_angle, forward, right, NULL);

    VectorScale(forward, -3, ent->client->kick_origin);
    ent->client->kick_angles[0] = -3;

    VectorSet(offset, 0, 7,  ent->viewheight - 8);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);
    fire_rail(ent, start, forward, damage, kick);

    // send muzzle flash
    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte(MZ_RAILGUN | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    ent->client->ps.gunframe++;
    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index]--;
}


void Weapon_Railgun(edict_t *ent)
{
    static int  pause_frames[]  = {56, 0};
    static int  fire_frames[]   = {4, 0};

    Weapon_Generic(ent, 3, 18, 56, 61, pause_frames, fire_frames, weapon_railgun_fire);
}


/*
======================================================================

BFG10K

======================================================================
*/

void weapon_bfg_fire(edict_t *ent)
{
    vec3_t  offset, start;
    vec3_t  forward, right;
    int     damage;
    float   damage_radius = 1000;

    if (deathmatch->value)
        damage = 200;
    else
        damage = 500;

    if (ent->client->ps.gunframe == 9) {
        // send muzzle flash
        gi.WriteByte(svc_muzzleflash);
        gi.WriteShort(ent - g_edicts);
        gi.WriteByte(MZ_BFG | is_silenced);
        gi.multicast(ent->s.origin, MULTICAST_PVS);

        ent->client->ps.gunframe++;

        PlayerNoise(ent, start, PNOISE_WEAPON);
        return;
    }

    // cells can go down during windup (from power armor hits), so
    // check again and abort firing if we don't have enough now
    if (ent->client->pers.inventory[ent->client->ammo_index] < 50) {
        ent->client->ps.gunframe++;
        return;
    }

    damage *= damage_multiplier;

    AngleVectors(ent->client->v_angle, forward, right, NULL);

    VectorScale(forward, -2, ent->client->kick_origin);

    // make a big pitch kick with an inverse fall
    ent->client->v_dmg_pitch = -40;
    ent->client->v_dmg_roll = crandom() * 8;
    ent->client->v_dmg_time = level.time + DAMAGE_TIME;

    VectorSet(offset, 8, 8, ent->viewheight - 8);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);
    fire_bfg(ent, start, forward, damage, 400, damage_radius);

    ent->client->ps.gunframe++;

    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index] -= 50;
}

void Weapon_BFG(edict_t *ent)
{
    static int  pause_frames[]  = {39, 45, 50, 55, 0};
    static int  fire_frames[]   = {9, 17, 0};

    Weapon_Generic(ent, 8, 32, 55, 58, pause_frames, fire_frames, weapon_bfg_fire);
}


//======================================================================

/*
 * Forward declaration for fire_flaregun(), which is defined in
 * g_weapon.c.
 */
void fire_flaregun(edict_t *self, vec3_t start, vec3_t aimdir, int damage,
	int speed, float timer, float damage_radius);
/*
 * weapon_flaregun_fire (edict_t *ent)
 *
 * Basically used to wrap the call to fire_flaregun(), this function
 * calculates all the parameters needed by fire_flaregun.  Calls
 * fire_flaregun and then subtracts 1 from the firing entity's
 * cell stash.
 */
void weapon_flaregun_fire(edict_t *ent)
{
	vec3_t offset;
	vec3_t forward, right;
	vec3_t start;

	// Setup the parameters used in the call to fire_flaregun() 
	 // 
	VectorSet(offset, 8, 8, ent->viewheight - 8);
	AngleVectors(ent->client->v_angle, forward, right, NULL);
	P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

	VectorScale(forward, -2, ent->client->kick_origin);
	ent->client->kick_angles[0] = -1;

	// Make the flaregun actually shoot the flare 
	 // 
	fire_flaregun(ent, start, forward, 0, 800, 25, 0);

	gi.WriteByte(svc_muzzleflash);
	gi.WriteShort(ent - g_edicts);
	gi.WriteByte(MZ_FLARE | is_silenced);
	gi.multicast(ent->s.origin, MULTICAST_PVS);

	// Bump the gunframe 
	 // 
	ent->client->ps.gunframe++;

	PlayerNoise(ent, start, PNOISE_WEAPON);

	// Subtract one cell from our inventory 
	 // 
	if (!((int)dmflags->value & DF_INFINITE_AMMO))
		ent->client->pers.inventory[ent->client->ammo_index]--;
}

/*
 * Weapon_FlareGun (edict_t *ent)
 *
 * This is the function that is referenced in the itemlist structure
 * defined in g_items.c.  It is called every frame when our weapon is
 * active.  It calls Weapon_Generic() to handle per-frame weapon
 * handling (like animation and stuff).  Haven't delved too deeply
 * into Weapon_Generic()'s responsiblities... if someone has insight
 * drop me a line :)
 */
void Weapon_FlareGun(edict_t *ent)
{
	static int pause_frames[] = { 39, 45, 50, 53, 0 };
	static int fire_frames[] = { 9, 17, 0 };
	// Check the top of p_weapon.c for definition of Weapon_Generic 
	// 
	Weapon_Generic(ent, 8, 13, 49, 53,
		pause_frames,
		fire_frames,
		weapon_flaregun_fire);
}
/*
======================================================================

MISSION-PACK WEAPONS PLACED BY THE RERELEASE MAPS

Both projectiles already existed before these were added - fire_ionripper came
in with monster_soldier_ripper and fire_plasma with monster_gladb - and the
client already parses and renders EF_IONRIPPER / MZ_IONRIPPER and the phalanx's
TE_PLASMA_EXPLOSION / MZ_PHALANX, so only the player-side weapon was missing.

Frame numbers and damage follow xatrix, whose v_boomer/v_shotx models these are.

======================================================================
*/

void weapon_ionripper_fire(edict_t *ent)
{
    vec3_t  start;
    vec3_t  forward, right;
    vec3_t  offset;
    vec3_t  tempang;
    int     damage;

    if (deathmatch->value)
        damage = 30;    // tone down for deathmatch
    else
        damage = 50;

    damage *= damage_multiplier;

    VectorCopy(ent->client->v_angle, tempang);
    tempang[YAW] += crandom();

    AngleVectors(tempang, forward, right, NULL);

    VectorScale(forward, -3, ent->client->kick_origin);
    ent->client->kick_angles[0] = -3;

    VectorSet(offset, 16, 7, ent->viewheight - 8);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    fire_ionripper(ent, start, forward, damage, 500, EF_IONRIPPER);

    // send muzzle flash
    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte(MZ_IONRIPPER | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    ent->client->ps.gunframe++;
    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index] -= ent->client->pers.weapon->quantity;

    if (ent->client->pers.inventory[ent->client->ammo_index] < 0)
        ent->client->pers.inventory[ent->client->ammo_index] = 0;
}

void Weapon_Ionripper(edict_t *ent)
{
    static int  pause_frames[] = {36, 0};
    static int  fire_frames[] = {5, 0};

    Weapon_Generic(ent, 4, 6, 36, 39, pause_frames, fire_frames, weapon_ionripper_fire);
}

void weapon_phalanx_fire(edict_t *ent)
{
    vec3_t  start;
    vec3_t  forward, right, up;
    vec3_t  offset;
    vec3_t  v;
    int     damage;
    float   damage_radius;
    int     radius_damage;

    damage = 70 + (int)(random() * 10.0f);
    radius_damage = 120;
    damage_radius = 120;

    damage *= damage_multiplier;
    radius_damage *= damage_multiplier;

    AngleVectors(ent->client->v_angle, forward, right, NULL);

    VectorScale(forward, -2, ent->client->kick_origin);
    ent->client->kick_angles[0] = -2;

    VectorSet(offset, 0, 8, ent->viewheight - 8);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    // the phalanx fires a pair of shells that diverge by 3 degrees; frame 7 is
    // the right barrel and pays for the ammo, frame 8 the left
    if (ent->client->ps.gunframe == 8) {
        v[PITCH] = ent->client->v_angle[PITCH];
        v[YAW]   = ent->client->v_angle[YAW] - 1.5f;
        v[ROLL]  = ent->client->v_angle[ROLL];
        AngleVectors(v, forward, right, up);

        radius_damage = 30;
        damage_radius = 120;

        fire_plasma(ent, start, forward, damage, 725, damage_radius, radius_damage);

        if (!((int)dmflags->value & DF_INFINITE_AMMO))
            ent->client->pers.inventory[ent->client->ammo_index]--;
    } else {
        v[PITCH] = ent->client->v_angle[PITCH];
        v[YAW]   = ent->client->v_angle[YAW] + 1.5f;
        v[ROLL]  = ent->client->v_angle[ROLL];
        AngleVectors(v, forward, right, up);

        fire_plasma(ent, start, forward, damage, 725, damage_radius, radius_damage);

        // send muzzle flash
        gi.WriteByte(svc_muzzleflash);
        gi.WriteShort(ent - g_edicts);
        gi.WriteByte(MZ_PHALANX | is_silenced);
        gi.multicast(ent->s.origin, MULTICAST_PVS);

        PlayerNoise(ent, start, PNOISE_WEAPON);
    }

    ent->client->ps.gunframe++;
}

void Weapon_Phalanx(edict_t *ent)
{
    static int  pause_frames[] = {29, 42, 55, 0};
    static int  fire_frames[] = {7, 8, 0};

    Weapon_Generic(ent, 5, 20, 58, 63, pause_frames, fire_frames, weapon_phalanx_fire);
}

/*
======================================================================

CHAINFIST (rogue)

Melee, no ammo. The gunframe juggling below is rogue's: three interchangeable
attack sequences that loop back to frame 6 while the fire button is held, picked
so the same one never runs twice in a row.

======================================================================
*/

#define CHAINFIST_REACH     64

static void chainfist_smoke(edict_t *ent)
{
    vec3_t  tempVec, forward, right, up;
    vec3_t  offset;

    AngleVectors(ent->client->v_angle, forward, right, up);
    VectorSet(offset, 8, 8, ent->viewheight - 4);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, tempVec);

    gi.WriteByte(svc_temp_entity);
    gi.WriteByte(TE_CHAINFIST_SMOKE);
    gi.WritePosition(tempVec);
    gi.unicast(ent, 0);
}

void weapon_chainfist_fire(edict_t *ent)
{
    vec3_t  offset;
    vec3_t  forward, right, up;
    vec3_t  start;
    int     damage;

    damage = 15;
    if (deathmatch->value)
        damage = 30;

    damage *= damage_multiplier;

    AngleVectors(ent->client->v_angle, forward, right, up);

    // kick back
    VectorScale(forward, -2, ent->client->kick_origin);
    ent->client->kick_angles[0] = -1;

    VectorSet(offset, 0, 8, ent->viewheight - 4);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    fire_player_melee(ent, start, forward, CHAINFIST_REACH, damage, 100, 1, MOD_CHAINFIST);

    PlayerNoise(ent, start, PNOISE_WEAPON);

    ent->client->ps.gunframe++;
    ent->client->pers.inventory[ent->client->ammo_index] -= ent->client->pers.weapon->quantity;
}

void Weapon_ChainFist(edict_t *ent)
{
    static int  pause_frames[] = {0};
    static int  fire_frames[] = {8, 9, 16, 17, 18, 30, 31, 0};
    float   chance;
    int     last_sequence = 0;

    if (ent->client->ps.gunframe == 13 || ent->client->ps.gunframe == 23)
        ent->client->ps.gunframe = 32;      // end of attack, go idle
    else if (ent->client->ps.gunframe == 42 && (rand() & 7)) {
        if (ent->client->pers.hand != CENTER_HANDED && random() < 0.4f)
            chainfist_smoke(ent);
    } else if (ent->client->ps.gunframe == 51 && (rand() & 7)) {
        if (ent->client->pers.hand != CENTER_HANDED && random() < 0.4f)
            chainfist_smoke(ent);
    }

    // set the appropriate weapon sound
    if (ent->client->weaponstate == WEAPON_FIRING)
        ent->client->weapon_sound = gi.soundindex("weapons/sawhit.wav");
    else if (ent->client->weaponstate == WEAPON_DROPPING)
        ent->client->weapon_sound = 0;
    else
        ent->client->weapon_sound = gi.soundindex("weapons/sawidle.wav");

    Weapon_Generic(ent, 4, 32, 57, 60, pause_frames, fire_frames, weapon_chainfist_fire);

    if (ent->client->buttons & BUTTON_ATTACK) {
        if (ent->client->ps.gunframe == 13 ||
            ent->client->ps.gunframe == 23 ||
            ent->client->ps.gunframe == 32) {
            last_sequence = ent->client->ps.gunframe;
            ent->client->ps.gunframe = 6;
        }
    }

    if (ent->client->ps.gunframe == 6) {
        chance = random();

        if (last_sequence == 13)        // if we just did sequence 1, do 2 or 3
            chance -= 0.34f;
        else if (last_sequence == 23)   // if we just did sequence 2, do 1 or 3
            chance += 0.33f;
        else if (last_sequence == 32) { // if we just did sequence 3, do 1 or 2
            if (chance >= 0.33f)
                chance += 0.34f;
        }

        if (chance < 0.33f)
            ent->client->ps.gunframe = 14;
        else if (chance < 0.66f)
            ent->client->ps.gunframe = 24;
    }
}

/*
======================================================================

PROX LAUNCHER (rogue)

Lobs a prox mine. fire_prox and the mine's whole lifecycle are in g_weapon.c.

The pitch is clamped to -62.5 so that aiming straight up does not lob the mine
out behind you - that clamp is a rerelease fix, not rogue behaviour, and it is
worth keeping because the arc here is the same.

======================================================================
*/

void weapon_prox_fire(edict_t *ent)
{
    vec3_t  start;
    vec3_t  forward, right, up;
    vec3_t  offset;
    vec3_t  v;

    VectorCopy(ent->client->v_angle, v);
    if (v[PITCH] < -62.5f)
        v[PITCH] = -62.5f;

    AngleVectors(v, forward, right, up);

    VectorScale(forward, -2, ent->client->kick_origin);
    ent->client->kick_angles[0] = -1;

    VectorSet(offset, 8, 0, ent->viewheight - 8);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    fire_prox(ent, start, forward, damage_multiplier, 600);

    // Weapon_Generic1 does NOT advance the frame while gunframe is listed in
    // fire_frames - the fire function owns its own stepping. Without this the
    // launcher sits on frame 6 and lobs a mine every think, i.e. 10 a second
    // until they detonate in your face. Repeating weapons like the ETF rifle
    // set the frame explicitly instead; a single-shot one just steps past.
    ent->client->ps.gunframe++;

    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte(MZ_PROX | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index] -= ent->client->pers.weapon->quantity;
}

void Weapon_ProxLauncher(edict_t *ent)
{
    static int  pause_frames[] = {34, 51, 59, 0};
    static int  fire_frames[]  = {6, 0};

    Weapon_Generic(ent, 5, 16, 59, 64, pause_frames, fire_frames, weapon_prox_fire);
}

/*
======================================================================

ETF RIFLE (rogue)

Fires flechettes. `fire_flechette` already existed in this tree because the
gun commander shoots them, so the gun is the item plus these two functions.

The 6<->7 gunframe ping-pong is done HERE rather than by Weapon_Generic:
Weapon_Generic1 does not advance the frame on a frame listed in fire_frames,
so a repeating weapon owns its own frame stepping. That is the same contract
the hyperblaster uses, and it is why the button test below has to set the
frame to 8 (FRAME_FIRE_LAST + 1) to break out of the firing loop - without it
the weapon would fire forever after one press.

The rerelease calls this weapon_nailgun on some maps; that spelling is already
resolved onto weapon_etf_rifle by item_classname_aliases[] in g_spawn.c.

Damage 10 and speed 1150 are the RERELEASE values. Rogue shipped 750; per the
scope rule the rerelease game gets rerelease behaviour.

MZ_ETF_RIFLE_2 does not exist in this tree - the rerelease added it to
alternate the flash between the two barrels. Both frames use MZ_ETF_RIFLE.

======================================================================
*/

void weapon_etf_rifle_fire(edict_t *ent)
{
    vec3_t  start;
    vec3_t  forward, right, up;
    vec3_t  offset;
    vec3_t  v;
    int     damage = 10;
    int     kick = 3;
    int     i;

    // Releasing the trigger leaves the fire frames, which lets Weapon_Generic
    // walk the gun back to idle.
    if (!(ent->client->buttons & BUTTON_ATTACK)) {
        ent->client->ps.gunframe = 8;
        return;
    }

    if (ent->client->ps.gunframe == 6)
        ent->client->ps.gunframe = 7;
    else
        ent->client->ps.gunframe = 6;

    if (ent->client->pers.inventory[ent->client->ammo_index] < ent->client->pers.weapon->quantity) {
        ent->client->ps.gunframe = 8;
        NoAmmoWeaponChange(ent);
        return;
    }

    damage *= damage_multiplier;
    kick *= damage_multiplier;

    for (i = 0; i < 3; i++) {
        ent->client->kick_origin[i] = crandom() * 0.85f;
        ent->client->kick_angles[i] = crandom() * 0.85f;
    }

    // The two barrels sit a couple of units apart.
    //
    // offset[2] MUST carry ent->viewheight: this tree's P_ProjectSource
    // projects from the raw point it is handed (ent->s.origin, the player's
    // centre), while the rerelease's projects from origin + viewheight. So the
    // rerelease's literal -8 means "8 below the EYE" and copying it verbatim
    // spawned the flechettes ~30 units low, out of the player's waist.
    if (ent->client->ps.gunframe == 6)
        VectorSet(offset, 15, 8, ent->viewheight - 8);
    else
        VectorSet(offset, 15, 6, ent->viewheight - 8);

    VectorAdd(ent->client->v_angle, ent->client->kick_angles, v);
    AngleVectors(v, forward, right, up);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    fire_flechette(ent, start, forward, damage, 1150, kick);

    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte(MZ_ETF_RIFLE | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index] -= ent->client->pers.weapon->quantity;

    ent->client->anim_priority = ANIM_ATTACK;
    if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
        ent->s.frame = FRAME_crattak1 - (int)(random() + 0.25f);
        ent->client->anim_end = FRAME_crattak9;
    } else {
        ent->s.frame = FRAME_attack1 - (int)(random() + 0.25f);
        ent->client->anim_end = FRAME_attack8;
    }
}

void Weapon_ETF_Rifle(edict_t *ent)
{
    static int  pause_frames[] = {18, 28, 0};
    static int  fire_frames[]  = {6, 7, 0};

    Weapon_Generic(ent, 4, 7, 37, 41, pause_frames, fire_frames, weapon_etf_rifle_fire);
}

/*
======================================================================

PLASMA BEAM / HEATBEAM (rogue)

Registered under both classnames: rogue calls it weapon_plasmabeam, the
rerelease calls it weapon_heatbeam, and the MGU maps use both.

The view model swaps between v_beamer and v_beamer2 while firing - that is the
whole "beam is live" animation, so the gunindex is set explicitly here rather
than left to ChangeWeapon.

======================================================================
*/

#define HEATBEAM_DM_DMG     15
#define HEATBEAM_SP_DMG     15

void Heatbeam_Fire(edict_t *ent)
{
    vec3_t  start;
    vec3_t  forward, right, up;
    vec3_t  offset;
    int     damage;
    int     kick;

    if (deathmatch->value) {
        damage = HEATBEAM_DM_DMG;
        kick = 75;      // really knock 'em around in deathmatch
    } else {
        damage = HEATBEAM_SP_DMG;
        kick = 30;
    }

    ent->client->ps.gunframe++;
    ent->client->ps.gunindex = gi.modelindex("models/weapons/v_beamer2/tris.md2");

    damage *= damage_multiplier;
    kick *= damage_multiplier;

    VectorClear(ent->client->kick_origin);
    VectorClear(ent->client->kick_angles);

    AngleVectors(ent->client->v_angle, forward, right, up);

    // this offset is the "view" offset for the beam start, used by the trace
    VectorSet(offset, 7, 2, ent->viewheight - 3);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    // this offset is the entity offset
    VectorSet(offset, 2, 7, -3);

    fire_heatbeam(ent, start, forward, offset, damage, kick, false);

    // send muzzle flash
    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(ent - g_edicts);
    gi.WriteByte(MZ_HEATBEAM | is_silenced);
    gi.multicast(ent->s.origin, MULTICAST_PVS);

    PlayerNoise(ent, start, PNOISE_WEAPON);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index] -= ent->client->pers.weapon->quantity;

    ent->client->anim_priority = ANIM_ATTACK;
    if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
        ent->s.frame = FRAME_crattak1 - 1;
        ent->client->anim_end = FRAME_crattak9;
    } else {
        ent->s.frame = FRAME_attack1 - 1;
        ent->client->anim_end = FRAME_attack8;
    }
}

void Weapon_Heatbeam(edict_t *ent)
{
    static int  pause_frames[] = {35, 0};
    static int  fire_frames[] = {9, 10, 11, 12, 0};

    if (ent->client->weaponstate == WEAPON_FIRING) {
        ent->client->weapon_sound = gi.soundindex("weapons/bfg__l1a.wav");

        if (ent->client->pers.inventory[ent->client->ammo_index] >= 2 &&
            (ent->client->buttons & BUTTON_ATTACK)) {
            if (ent->client->ps.gunframe >= 13)
                ent->client->ps.gunframe = 9;
            ent->client->ps.gunindex = gi.modelindex("models/weapons/v_beamer2/tris.md2");
        } else {
            ent->client->ps.gunframe = 13;
            ent->client->ps.gunindex = gi.modelindex("models/weapons/v_beamer/tris.md2");
        }
    } else {
        ent->client->ps.gunindex = gi.modelindex("models/weapons/v_beamer/tris.md2");
        ent->client->weapon_sound = 0;
    }

    Weapon_Generic(ent, 8, 12, 39, 44, pause_frames, fire_frames, Heatbeam_Fire);
}

/*
======================================================================

TESLA MINE - player side (rogue)

Thrown like a hand grenade, but it never cooks off in your hand, so the
grenade's "detonate if you hold too long" branch is absent. Rogue routes this
through a generic Throw_Generic; this tree has vanilla's hand-rolled
Weapon_Grenade instead, so the throw state machine is spelled out here against
the v_tesla frame layout (fire 1..8, idle 9..32, throw on frame 2).

======================================================================
*/

#define TESLA_FRAME_FIRE_LAST   8
#define TESLA_FRAME_IDLE_FIRST  9
#define TESLA_FRAME_IDLE_LAST   32
#define TESLA_FRAME_THROW_HOLD  1
#define TESLA_FRAME_THROW_FIRE  2

static void weapon_tesla_fire(edict_t *ent)
{
    vec3_t  offset;
    vec3_t  forward, right;
    vec3_t  start;
    float   timer;
    int     speed;

    AngleVectors(ent->client->v_angle, forward, right, NULL);
    VectorSet(offset, 0, -4, ent->viewheight - 22);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    // the longer it was held, the harder it is thrown - same curve as a grenade
    timer = (ent->client->grenade_framenum - level.framenum) * FRAMETIME;
    speed = GRENADE_MINSPEED + (GRENADE_TIMER - timer) * ((GRENADE_MAXSPEED - GRENADE_MINSPEED) / GRENADE_TIMER);
    if (speed > GRENADE_MAXSPEED)
        speed = GRENADE_MAXSPEED;

    fire_tesla(ent, start, forward, damage_multiplier, speed);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index]--;

    ent->client->grenade_framenum = level.framenum + 1.0f * BASE_FRAMERATE;

    if (ent->deadflag || ent->s.modelindex != 255)  // VWep animations screw up corpses
        return;

    if (ent->health <= 0)
        return;

    if (ent->client->ps.pmove.pm_flags & PMF_DUCKED) {
        ent->client->anim_priority = ANIM_ATTACK;
        ent->s.frame = FRAME_crattak1 - 1;
        ent->client->anim_end = FRAME_crattak3;
    } else {
        ent->client->anim_priority = ANIM_REVERSE;
        ent->s.frame = FRAME_wave08;
        ent->client->anim_end = FRAME_wave01;
    }
}

void Weapon_Tesla(edict_t *ent)
{
    static int  pause_frames[] = {21, 0};
    int         n;

    // the view model swaps to v_tesla2 while the mine is in hand
    if (ent->client->ps.gunframe > 1 && ent->client->ps.gunframe < 9)
        ent->client->ps.gunindex = gi.modelindex("models/weapons/v_tesla2/tris.md2");
    else
        ent->client->ps.gunindex = gi.modelindex("models/weapons/v_tesla/tris.md2");

    if (ent->client->newweapon && ent->client->weaponstate == WEAPON_READY) {
        ChangeWeapon(ent);
        return;
    }

    if (ent->client->weaponstate == WEAPON_ACTIVATING) {
        ent->client->weaponstate = WEAPON_READY;
        ent->client->ps.gunframe = TESLA_FRAME_IDLE_FIRST;
        return;
    }

    if (ent->client->weaponstate == WEAPON_READY) {
        if ((ent->client->latched_buttons | ent->client->buttons) & BUTTON_ATTACK) {
            ent->client->latched_buttons &= ~BUTTON_ATTACK;

            if (ent->client->pers.inventory[ent->client->ammo_index]) {
                ent->client->ps.gunframe = 1;
                ent->client->weaponstate = WEAPON_FIRING;
                ent->client->grenade_framenum = 0;
            } else {
                if (level.framenum >= ent->pain_debounce_framenum) {
                    gi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);
                    ent->pain_debounce_framenum = level.framenum + 1 * BASE_FRAMERATE;
                }
                NoAmmoWeaponChange(ent);
            }
            return;
        }

        if (ent->client->ps.gunframe == TESLA_FRAME_IDLE_LAST) {
            ent->client->ps.gunframe = TESLA_FRAME_IDLE_FIRST;
            return;
        }

        for (n = 0; pause_frames[n]; n++) {
            if (ent->client->ps.gunframe == pause_frames[n]) {
                if (Q_rand() & 15)
                    return;
            }
        }

        ent->client->ps.gunframe++;
        return;
    }

    if (ent->client->weaponstate == WEAPON_FIRING) {
        if (ent->client->ps.gunframe == TESLA_FRAME_THROW_HOLD) {
            if (!ent->client->grenade_framenum)
                ent->client->grenade_framenum = level.framenum + (GRENADE_TIMER + 0.2f) * BASE_FRAMERATE;

            // a tesla never cooks off in your hand - hold as long as you like
            if (ent->client->buttons & BUTTON_ATTACK)
                return;
        }

        if (ent->client->ps.gunframe == TESLA_FRAME_THROW_FIRE) {
            ent->client->weapon_sound = 0;
            weapon_tesla_fire(ent);
        }

        if (ent->client->ps.gunframe == TESLA_FRAME_FIRE_LAST &&
            level.framenum < ent->client->grenade_framenum)
            return;

        ent->client->ps.gunframe++;

        if (ent->client->ps.gunframe == TESLA_FRAME_IDLE_FIRST) {
            ent->client->grenade_framenum = 0;
            ent->client->weaponstate = WEAPON_READY;
        }
    }
}

/*
======================================================================

DISRUPTOR / DISINTEGRATOR - player side (rogue)

Unlike every other weapon here this one needs a target *before* it fires: the
bolt homes, so weapon_tracker_fire traces for something alive and damageable and
hands it to fire_tracker as the enemy. A point trace is tried first and a boxed
trace only as a fallback, so the crosshair takes priority over near-misses.
With no target found the bolt flies straight and simply expires.

======================================================================
*/

void weapon_tracker_fire(edict_t *self)
{
    vec3_t      forward, right;
    vec3_t      start;
    vec3_t      end;
    vec3_t      offset;
    edict_t     *enemy;
    trace_t     tr;
    int         damage;
    vec3_t      mins, maxs;

    if (deathmatch->value)
        damage = 30;
    else
        damage = 45;

    damage *= damage_multiplier;

    VectorSet(mins, -16, -16, -16);
    VectorSet(maxs, 16, 16, 16);
    AngleVectors(self->client->v_angle, forward, right, NULL);
    VectorSet(offset, 24, 8, self->viewheight - 8);
    P_ProjectSource(self, self->s.origin, offset, forward, right, start);

    VectorMA(start, 8192, forward, end);
    enemy = NULL;
    tr = gi.trace(start, vec3_origin, vec3_origin, end, self, MASK_SHOT);

    if (tr.ent != world) {
        if ((tr.ent->svflags & SVF_MONSTER) || tr.ent->client ||
            (tr.ent->svflags & SVF_DAMAGEABLE)) {
            if (tr.ent->health > 0)
                enemy = tr.ent;
        }
    } else {
        // nothing under the crosshair - widen the search a little
        tr = gi.trace(start, mins, maxs, end, self, MASK_SHOT);

        if (tr.ent != world) {
            if ((tr.ent->svflags & SVF_MONSTER) || tr.ent->client ||
                (tr.ent->svflags & SVF_DAMAGEABLE)) {
                if (tr.ent->health > 0)
                    enemy = tr.ent;
            }
        }
    }

    VectorScale(forward, -2, self->client->kick_origin);
    self->client->kick_angles[0] = -1;

    fire_tracker(self, start, forward, damage, 1000, enemy);

    // send muzzle flash
    gi.WriteByte(svc_muzzleflash);
    gi.WriteShort(self - g_edicts);
    gi.WriteByte(MZ_TRACKER);
    gi.multicast(self->s.origin, MULTICAST_PVS);

    PlayerNoise(self, start, PNOISE_WEAPON);

    self->client->ps.gunframe++;

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        self->client->pers.inventory[self->client->ammo_index] -= self->client->pers.weapon->quantity;
}

void Weapon_Disintegrator(edict_t *ent)
{
    static int  pause_frames[] = {14, 19, 23, 0};
    static int  fire_frames[] = {5, 0};

    Weapon_Generic(ent, 4, 9, 29, 34, pause_frames, fire_frames, weapon_tracker_fire);
}

/*
======================================================================

TRAP - player side (xatrix)

Same throw state machine as the hand grenade, down to the frame numbers, so
this mirrors Weapon_Grenade above rather than xatrix's copy. Unlike the tesla
the trap *does* go off in your hand if you hold it too long.

======================================================================
*/

void weapon_trap_fire(edict_t *ent, bool held)
{
    vec3_t  offset;
    vec3_t  forward, right;
    vec3_t  start;
    int     damage = 125;
    float   timer;
    int     speed;
    float   radius;

    radius = damage + 40;
    damage *= damage_multiplier;

    VectorSet(offset, 8, 8, ent->viewheight - 8);
    AngleVectors(ent->client->v_angle, forward, right, NULL);
    P_ProjectSource(ent, ent->s.origin, offset, forward, right, start);

    timer = (ent->client->grenade_framenum - level.framenum) * FRAMETIME;
    speed = GRENADE_MINSPEED + (GRENADE_TIMER - timer) * ((GRENADE_MAXSPEED - GRENADE_MINSPEED) / GRENADE_TIMER);
    fire_trap(ent, start, forward, damage, speed, timer, radius, held);

    if (!((int)dmflags->value & DF_INFINITE_AMMO))
        ent->client->pers.inventory[ent->client->ammo_index]--;

    ent->client->grenade_framenum = level.framenum + 1.0f * BASE_FRAMERATE;
}

void Weapon_Trap(edict_t *ent)
{
    if (ent->client->newweapon && ent->client->weaponstate == WEAPON_READY) {
        ChangeWeapon(ent);
        return;
    }

    if (ent->client->weaponstate == WEAPON_ACTIVATING) {
        ent->client->weaponstate = WEAPON_READY;
        ent->client->ps.gunframe = 16;
        return;
    }

    if (ent->client->weaponstate == WEAPON_READY) {
        if ((ent->client->latched_buttons | ent->client->buttons) & BUTTON_ATTACK) {
            ent->client->latched_buttons &= ~BUTTON_ATTACK;

            if (ent->client->pers.inventory[ent->client->ammo_index]) {
                ent->client->ps.gunframe = 1;
                ent->client->weaponstate = WEAPON_FIRING;
                ent->client->grenade_framenum = 0;
            } else {
                if (level.framenum >= ent->pain_debounce_framenum) {
                    gi.sound(ent, CHAN_VOICE, gi.soundindex("weapons/noammo.wav"), 1, ATTN_NORM, 0);
                    ent->pain_debounce_framenum = level.framenum + 1 * BASE_FRAMERATE;
                }
                NoAmmoWeaponChange(ent);
            }
            return;
        }

        if (ent->client->ps.gunframe == 29 || ent->client->ps.gunframe == 34 ||
            ent->client->ps.gunframe == 39 || ent->client->ps.gunframe == 48) {
            if (Q_rand() & 15)
                return;
        }

        if (++ent->client->ps.gunframe > 48)
            ent->client->ps.gunframe = 16;
        return;
    }

    if (ent->client->weaponstate == WEAPON_FIRING) {
        if (ent->client->ps.gunframe == 5)
            gi.sound(ent, CHAN_WEAPON, gi.soundindex("weapons/trapcock.wav"), 1, ATTN_NORM, 0);

        if (ent->client->ps.gunframe == 11) {
            if (!ent->client->grenade_framenum) {
                ent->client->grenade_framenum = level.framenum + (GRENADE_TIMER + 0.2f) * BASE_FRAMERATE;
                ent->client->weapon_sound = gi.soundindex("weapons/traploop.wav");
            } else if (M_RereleaseGame() && !ent->client->grenade_blew_up) {
                // [Update 1] keep the primed hiss going for the whole hold
                ent->client->weapon_sound = gi.soundindex("weapons/traploop.wav");
            }

            // they waited too long, it goes off in their hand
            if (!ent->client->grenade_blew_up && level.framenum >= ent->client->grenade_framenum) {
                ent->client->weapon_sound = 0;
                weapon_trap_fire(ent, true);
                ent->client->grenade_blew_up = true;
            }

            if (ent->client->buttons & BUTTON_ATTACK)
                return;

            if (ent->client->grenade_blew_up) {
                if (level.framenum >= ent->client->grenade_framenum) {
                    ent->client->ps.gunframe = 15;
                    ent->client->grenade_blew_up = false;
                } else {
                    return;
                }
            }
        }

        if (ent->client->ps.gunframe == 12) {
            ent->client->weapon_sound = 0;
            weapon_trap_fire(ent, false);

            if (ent->client->pers.inventory[ent->client->ammo_index] == 0)
                NoAmmoWeaponChange(ent);
        }

        if (ent->client->ps.gunframe == 15 && level.framenum < ent->client->grenade_framenum)
            return;

        ent->client->ps.gunframe++;

        if (ent->client->ps.gunframe == 16) {
            ent->client->grenade_framenum = 0;
            ent->client->weaponstate = WEAPON_READY;
        }
    }
}
