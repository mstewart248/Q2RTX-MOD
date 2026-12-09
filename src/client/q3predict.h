/*
Copyright (C) 2026 Q2RTX contributors

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.
*/

// Quake III's movement for our own player on a Quake III server (q3predict.c):
// one usercmd from (ps), as the server runs it; the steps up it took
// (fired: the shots it fired; team_arena: Team Arena's stats, STAT_WEAPONS 3)
float Q3PM_Move(q3c_ps_t *ps, const q3usercmd_t *cmd, bool pmove_fixed, int pmove_msec,
                bool team_arena, int *fired);
// ...then its jump pads (a pad's push) and teleporters (true: stop there)
bool Q3PM_TouchTriggers(q3c_ps_t *ps, const q3c_trigger_t *triggers, int count);
