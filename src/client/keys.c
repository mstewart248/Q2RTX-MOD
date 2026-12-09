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

#include "client.h"

static keywaitcb_t  key_wait_cb;
static void         *key_wait_arg;

static char     *keybindings[256];

/*
PER-GAME BINDINGS (GitHub #48: "having all these games share binds,
particularly Quake 2 and Quake 3"). keybindings[] above is every game's; a
key may also have a binding of its own in one game (bindgame q2|q3|q1 <key>
<command>), which takes its place while that game is played - Quake III's
"useitem" and Quake II's "invuse" on the same key, say. NULL here: the shared
binding; "": nothing in that game. Which game is being played: Key_PlayedGame
(Doom 3 has its own engine and keys, and no layer). Written after the shared
binds (Key_WriteBindings); unbindall clears them too, so default.cfg resets
everything. The menu's bind rows edit the layer ui_bind_game names.
*/
static char     *keybindings_game[KEY_BINDGAMES][256];

static const char *const key_bindgame_names[KEY_BINDGAMES] = { "q2", "q3", "q1" };

// the layer each '+' key went down in, so its key up sends the same button's
// '-' even if the game changed under it (KEY_BINDGAME_NONE: the shared one)
static signed char  key_down_game[256];

static cvar_t   *ui_bind_game;

static unsigned key_bind_serial;    // Key_BindSerial, below

// bitmap of keys not passed to interpreter while in console
static byte     consolekeys[256 / 8];

// key to map to if shift held down in console
static byte     keyshift[256];

// key down status: if > 1, it is auto-repeating
static byte     keydown[256];

// number of keys down for BUTTON_ANY
static int      anykeydown;

// bitmap for generating button up commands
static byte     buttondown[256 / 8];

static bool     key_overstrike;

typedef struct keyname_s {
    char    *name;
    int     keynum;
} keyname_t;

#define K(x) { #x, K_##x }

static const keyname_t keynames[] = {
    K(BACKSPACE),
    K(TAB),
    K(ENTER),
    K(PAUSE),
    K(ESCAPE),
    K(SPACE),

    K(UPARROW),
    K(DOWNARROW),
    K(LEFTARROW),
    K(RIGHTARROW),

    K(ALT),
    K(LALT),
    K(RALT),
    K(CTRL),
    K(LCTRL),
    K(RCTRL),
    K(SHIFT),
    K(LSHIFT),
    K(RSHIFT),

    K(F1),
    K(F2),
    K(F3),
    K(F4),
    K(F5),
    K(F6),
    K(F7),
    K(F8),
    K(F9),
    K(F10),
    K(F11),
    K(F12),

    K(INS),
    K(DEL),
    K(PGDN),
    K(PGUP),
    K(HOME),
    K(END),

    K(102ND),

    K(NUMLOCK),
    K(CAPSLOCK),
    K(SCROLLOCK),
    K(LWINKEY),
    K(RWINKEY),
    K(MENU),
    K(PRINTSCREEN),

    K(KP_HOME),
    K(KP_UPARROW),
    K(KP_PGUP),
    K(KP_LEFTARROW),
    K(KP_5),
    K(KP_RIGHTARROW),
    K(KP_END),
    K(KP_DOWNARROW),
    K(KP_PGDN),
    K(KP_ENTER),
    K(KP_INS),
    K(KP_DEL),
    K(KP_SLASH),
    K(KP_MINUS),
    K(KP_PLUS),
    K(KP_MULTIPLY),

    K(MOUSE1),
    K(MOUSE2),
    K(MOUSE3),
    K(MOUSE4),
    K(MOUSE5),
    K(MOUSE6),
    K(MOUSE7),
    K(MOUSE8),

    K(MWHEELUP),
    K(MWHEELDOWN),
    K(MWHEELRIGHT),
    K(MWHEELLEFT),

    K(PAD_A),
    K(PAD_B),
    K(PAD_X),
    K(PAD_Y),
    K(PAD_BACK),
    K(PAD_GUIDE),
    K(PAD_START),
    K(PAD_LSTICK),
    K(PAD_RSTICK),
    K(PAD_LSHOULDER),
    K(PAD_RSHOULDER),
    K(PAD_DPAD_UP),
    K(PAD_DPAD_DOWN),
    K(PAD_DPAD_LEFT),
    K(PAD_DPAD_RIGHT),
    K(PAD_MISC1),
    K(PAD_PADDLE1),
    K(PAD_PADDLE2),
    K(PAD_PADDLE3),
    K(PAD_PADDLE4),
    K(PAD_TOUCHPAD),
    K(PAD_LTRIGGER),
    K(PAD_RTRIGGER),

    {"SEMICOLON", ';'}, // because a raw semicolon seperates commands

    {NULL, 0}
};

#undef K

//============================================================================

/*
===================
Key_GetOverstrikeMode
===================
*/
bool Key_GetOverstrikeMode(void)
{
    return key_overstrike;
}

/*
===================
Key_SetOverstrikeMode
===================
*/
void Key_SetOverstrikeMode(bool overstrike)
{
    key_overstrike = overstrike;
}

/*
===================
Key_GetDest
===================
*/
keydest_t Key_GetDest(void)
{
    return cls.key_dest;
}

/*
===================
Key_SetDest
===================
*/
void Key_SetDest(keydest_t dest)
{
    int diff;

// if not connected, console or menu should be up
    if (cls.state < ca_active && !(dest & (KEY_MENU | KEY_CONSOLE))) {
        dest |= KEY_CONSOLE;
    }

    diff = cls.key_dest ^ dest;
    cls.key_dest = dest;

// activate or deactivate mouse
    if (diff & (KEY_CONSOLE | KEY_MENU)) {
        IN_Activate();
        CL_CheckForPause();
    }

    if (dest == KEY_GAME) {
        anykeydown = 0;
    }
}

/*
===================
Key_IsDown

Returns key down status: if > 1, it is auto-repeating
===================
*/
int Key_IsDown(int key)
{
    if (key < 0 || key > 255) {
        return 0;
    }

    return keydown[key];
}

/*
===================
Key_AnyKeyDown

Returns total number of keys down.
===================
*/
int Key_AnyKeyDown(void)
{
    return anykeydown;
}

/*
===================
Key_StringToKeynum

Returns a key number to be used to index keybindings[] by looking at
the given string.  Single ascii characters return themselves, while
the K_* names are matched up.
===================
*/
int Key_StringToKeynum(const char *str)
{
    const keyname_t *kn;

    if (!str || !str[0])
        return -1;
    if (!str[1])
        return Q_tolower(str[0]);

    for (kn = keynames; kn->name; kn++) {
        if (!Q_stricmp(str, kn->name))
            return kn->keynum;
    }
    return -1;
}

/*
===================
Key_KeynumToString

Returns a string (either a single ascii char, or a K_* name) for the
given keynum.
FIXME: handle quote special (general escape sequence?)
===================
*/
char *Key_KeynumToString(int keynum)
{
    const keyname_t *kn;
    static char tinystr[2];

    if (keynum == -1)
        return "<KEY NOT FOUND>";

    if (keynum > 32 && keynum < 127 && keynum != ';' && keynum != '"') {
        // printable ascii
        tinystr[0] = keynum;
        tinystr[1] = 0;
        return tinystr;
    }

    for (kn = keynames; kn->name; kn++)
        if (keynum == kn->keynum)
            return kn->name;

    return "<UNKNOWN KEYNUM>";
}

/*
===================
Key_GetBinding

Returns the name of the first key found.
===================
*/
/*
Which game's own bindings are in force: the guns in your hands first - Quake
under its own progs or with Quake's guns, Quake III with its guns - and with
Quake II's guns the map's game (a Quake III arena, a Quake map). None outside
a level, nor in Doom 3, whose keys are its own (doom3.c).
*/
static int Key_PlayedGame(void)
{
    if (cls.state != ca_active || CL_D3_Active())
        return KEY_BINDGAME_NONE;
    if (cl.q1vm[0] || CL_Q1W_Self() || (cl.q1_weapons && !cl.q3_weapons))
        return KEY_BINDGAME_Q1;
    if (CL_Q3W_Self())
        return KEY_BINDGAME_Q3;
    if (cl.bsp && cl.bsp->q3)
        return KEY_BINDGAME_Q3;
    if (cl.bsp && cl.bsp->q1)
        return KEY_BINDGAME_Q1;
    return KEY_BINDGAME_Q2;
}

// a key's binding in a game's layer, else the shared one (game < 0: shared)
static char *Key_BindingIn(int game, int key)
{
    if (game >= 0 && game < KEY_BINDGAMES && keybindings_game[game][key])
        return keybindings_game[game][key];
    return keybindings[key];
}

// what a key does now, in the game being played (Key_PlayedGame)
static char *Key_ActiveBinding(int key)
{
    return Key_BindingIn(Key_PlayedGame(), key);
}

// the first key that does this now - the game's own binding counts
char *Key_GetBinding(const char *binding)
{
    int key;

    for (key = 0; key < 256; key++) {
        char *kb = Key_ActiveBinding(key);

        if (kb && !Q_stricmp(kb, binding)) {
            return Key_KeynumToString(key);
        }
    }

    return "";
}

/*
===================
Key_GetBindingForKey

Returns the command bound to a given key.
===================
*/
char *Key_GetBindingForKey(int keynum)
{
	return keybindings[keynum];
}

/*
===================
Key_EnumBindings
===================
*/
int Key_EnumBindings(int key, const char *binding)
{
    if (key < 0) {
        key = 0;
    }
    for (; key < 256; key++) {
        if (keybindings[key]) {
            if (!Q_stricmp(keybindings[key], binding)) {
                return key;
            }
        }
    }

    return -1;
}

/*
===================
Key_EnumBindingsGame / Key_SetBindingGame / Key_UnbindGame / Key_BindEditGame

The menu's bind rows: the keys that do 'binding' in one game - its own
binding, or the shared one where it has none - and setting or clearing one
there. game KEY_BINDGAME_NONE is the shared table, as Key_EnumBindings and
Key_SetBinding. Key_BindEditGame: the layer the rows edit (ui_bind_game).
===================
*/
int Key_EnumBindingsGame(int game, int key, const char *binding)
{
    if (key < 0) {
        key = 0;
    }
    for (; key < 256; key++) {
        char *kb = Key_BindingIn(game, key);

        if (kb && !Q_stricmp(kb, binding)) {
            return key;
        }
    }

    return -1;
}

static void Key_SetLayer(int game, int keynum, const char *binding)
{
    key_bind_serial++;
    if (keybindings_game[game][keynum]) {
        Z_Free(keybindings_game[game][keynum]);
    }
    keybindings_game[game][keynum] = Z_CopyString(binding);
}

void Key_SetBindingGame(int game, int keynum, const char *binding)
{
    if (keynum < 0 || keynum > 255)
        return;
    if (game < 0 || game >= KEY_BINDGAMES) {
        Key_SetBinding(keynum, binding);
        return;
    }
    // the shared binding already does it: no binding of the game's own
    if (binding && keybindings[keynum] && !Q_stricmp(keybindings[keynum], binding))
        binding = NULL;
    Key_SetLayer(game, keynum, binding);
}

// the key does nothing in this game: its own binding goes, and a shared one
// is masked ("")
void Key_UnbindGame(int game, int keynum)
{
    if (keynum < 0 || keynum > 255)
        return;
    if (game < 0 || game >= KEY_BINDGAMES) {
        Key_SetBinding(keynum, NULL);
        return;
    }
    Key_SetLayer(game, keynum, keybindings[keynum] && keybindings[keynum][0] ? "" : NULL);
}

int Key_BindEditGame(void)
{
    int game = ui_bind_game ? ui_bind_game->integer : KEY_BINDGAME_NONE;

    return game >= 0 && game < KEY_BINDGAMES ? game : KEY_BINDGAME_NONE;
}

static void ui_bind_game_changed(cvar_t *self)
{
    key_bind_serial++;      // the open bind menu shows the other game's keys
}

/*
===================
Key_SetBinding
===================
*/
// key_bind_serial (top) is bumped by every binding change, so an open bind
// menu can tell it has to show them again (a "reset to defaults" row, a bind
// typed in the console)
unsigned Key_BindSerial(void)
{
    return key_bind_serial;
}

void Key_SetBinding(int keynum, const char *binding)
{
    if (keynum < 0 || keynum > 255)
        return;

    key_bind_serial++;

// free old binding
    if (keybindings[keynum]) {
        Z_Free(keybindings[keynum]);
    }

// allocate memory for new binding
    keybindings[keynum] = Z_CopyString(binding);
}

static void Key_Name_g(genctx_t *ctx)
{
    const keyname_t *k;

    ctx->ignorecase = true;
    for (k = keynames; k->name; k++)
        Prompt_AddMatch(ctx, k->name);
}

static void Key_Bound_g(genctx_t *ctx)
{
    int i;

    ctx->ignorecase = true;
    for (i = 0; i < 256; i++)
        if (keybindings[i])
            Prompt_AddMatch(ctx, Key_KeynumToString(i));
}

static void Key_Bind_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        Key_Name_g(ctx);
    } else {
        Com_Generic_c(ctx, argnum - 2);
    }
}

static void Key_Unbind_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        Key_Bound_g(ctx);
    }
}

/*
===================
Key_Unbind_f
===================
*/
static void Key_Unbind_f(void)
{
    int     b;

    if (Cmd_Argc() != 2) {
        Com_Printf("unbind <key> : remove commands from a key\n");
        return;
    }

    b = Key_StringToKeynum(Cmd_Argv(1));
    if (b == -1) {
        Com_Printf("\"%s\" isn't a valid key\n", Cmd_Argv(1));
        return;
    }

    Key_SetBinding(b, NULL);
}

/*
===================
Key_Unbindall_f
===================
*/
static void Key_Unbindall_f(void)
{
    int     i, g;

    for (i = 0; i < 256; i++)
        if (keybindings[i])
            Key_SetBinding(i, NULL);

    // every game's own too: default.cfg starts with this
    for (g = 0; g < KEY_BINDGAMES; g++)
        for (i = 0; i < 256; i++)
            if (keybindings_game[g][i])
                Key_SetLayer(g, i, NULL);
}

static int Key_BindGameNum(const char *name)
{
    int g;

    for (g = 0; g < KEY_BINDGAMES; g++)
        if (!Q_stricmp(name, key_bindgame_names[g]))
            return g;
    return -1;
}

/*
===================
Key_BindGame_f / Key_UnbindGame_f

bindgame <q2|q3|q1> <key> [command]: the key's binding in that game alone,
over the shared one (an empty command: nothing in that game).
unbindgame <q2|q3|q1> <key>: the shared binding again.
===================
*/
static void Key_BindGame_f(void)
{
    int c = Cmd_Argc(), g, b;

    if (c < 3) {
        Com_Printf("bindgame <q2|q3|q1> <key> [command] : a key's binding in one game only, "
                   "over the one every game shares (\"\" for nothing there)\n");
        return;
    }
    g = Key_BindGameNum(Cmd_Argv(1));
    if (g < 0) {
        Com_Printf("\"%s\" isn't a game: q2, q3 or q1\n", Cmd_Argv(1));
        return;
    }
    b = Key_StringToKeynum(Cmd_Argv(2));
    if (b == -1) {
        Com_Printf("\"%s\" isn't a valid key\n", Cmd_Argv(2));
        return;
    }

    if (c == 3) {
        if (keybindings_game[g][b])
            Com_Printf("\"%s\" in %s = \"%s\"\n", Cmd_Argv(2), key_bindgame_names[g], keybindings_game[g][b]);
        else
            Com_Printf("\"%s\" has no %s binding of its own\n", Cmd_Argv(2), key_bindgame_names[g]);
        return;
    }

    Key_SetLayer(g, b, Cmd_ArgsFrom(3));
}

static void Key_UnbindGame_f(void)
{
    int g, b;

    if (Cmd_Argc() != 3) {
        Com_Printf("unbindgame <q2|q3|q1> <key> : the key does what every game's binding says again\n");
        return;
    }
    g = Key_BindGameNum(Cmd_Argv(1));
    b = Key_StringToKeynum(Cmd_Argv(2));
    if (g < 0 || b == -1) {
        Com_Printf("unbindgame <q2|q3|q1> <key>\n");
        return;
    }
    Key_SetLayer(g, b, NULL);
}

static void Key_BindGame_c(genctx_t *ctx, int argnum)
{
    int g;

    if (argnum == 1) {
        for (g = 0; g < KEY_BINDGAMES; g++)
            Prompt_AddMatch(ctx, key_bindgame_names[g]);
    } else if (argnum == 2) {
        Key_Name_g(ctx);
    } else {
        Com_Generic_c(ctx, argnum - 3);
    }
}


/*
===================
Key_Bind_f
===================
*/
static void Key_Bind_f(void)
{
    int c, b;

    c = Cmd_Argc();

    if (c < 2) {
        Com_Printf("bind <key> [command] : attach a command to a key\n");
        return;
    }
    b = Key_StringToKeynum(Cmd_Argv(1));
    if (b == -1) {
        Com_Printf("\"%s\" isn't a valid key\n", Cmd_Argv(1));
        return;
    }

    if (c == 2) {
        if (keybindings[b])
            Com_Printf("\"%s\" = \"%s\"\n", Cmd_Argv(1), keybindings[b]);
        else
            Com_Printf("\"%s\" is not bound\n", Cmd_Argv(1));
        return;
    }

// copy the rest of the command line
    Key_SetBinding(b, Cmd_ArgsFrom(2));
}

/*
============
Key_WriteBindings

Writes lines containing "bind key value"
============
*/
void Key_WriteBindings(qhandle_t f)
{
    int     i, g;

    for (i = 0; i < 256; i++) {
        if (keybindings[i] && keybindings[i][0]) {
            FS_FPrintf(f, "bind %s \"%s\"\n", Key_KeynumToString(i),
                       keybindings[i]);
        }
    }

    // each game's own, "" included (nothing in that game)
    for (g = 0; g < KEY_BINDGAMES; g++) {
        for (i = 0; i < 256; i++) {
            if (keybindings_game[g][i]) {
                FS_FPrintf(f, "bindgame %s %s \"%s\"\n", key_bindgame_names[g],
                           Key_KeynumToString(i), keybindings_game[g][i]);
            }
        }
    }
}


/*
============
Key_Bindlist_f

============
*/
static void Key_Bindlist_f(void)
{
    int     i, g;

    for (i = 0; i < 256; i++) {
        if (keybindings[i] && keybindings[i][0]) {
            Com_Printf("%s \"%s\"\n", Key_KeynumToString(i),
                       keybindings[i]);
        }
    }
    for (g = 0; g < KEY_BINDGAMES; g++) {
        for (i = 0; i < 256; i++) {
            if (keybindings_game[g][i]) {
                Com_Printf("%s only: %s \"%s\"\n", key_bindgame_names[g],
                           Key_KeynumToString(i), keybindings_game[g][i]);
            }
        }
    }
}

static cmdreg_t c_keys[] = {
    { "bind", Key_Bind_f, Key_Bind_c },
    { "unbind", Key_Unbind_f, Key_Unbind_c },
    { "unbindall", Key_Unbindall_f },
    { "bindlist", Key_Bindlist_f },
    { "bindgame", Key_BindGame_f, Key_BindGame_c },
    { "unbindgame", Key_UnbindGame_f },

    { NULL }
};

/*
===================
Key_Init
===================
*/
void Key_Init(void)
{
    int     i;

//
// init ascii characters in console mode
//
    for (i = K_ASCIIFIRST; i <= K_ASCIILAST; i++)
        Q_SetBit(consolekeys, i);

#define K(x) \
    Q_SetBit(consolekeys, K_##x)

    K(BACKSPACE);
    K(TAB);
    K(ENTER);

    K(UPARROW);
    K(DOWNARROW);
    K(LEFTARROW);
    K(RIGHTARROW);

    K(ALT);
    K(LALT);
    K(RALT);
    K(CTRL);
    K(LCTRL);
    K(RCTRL);
    K(SHIFT);
    K(LSHIFT);
    K(RSHIFT);

    K(INS);
    K(DEL);
    K(PGDN);
    K(PGUP);
    K(HOME);
    K(END);

    K(KP_HOME);
    K(KP_UPARROW);
    K(KP_PGUP);
    K(KP_LEFTARROW);
    K(KP_5);
    K(KP_RIGHTARROW);
    K(KP_END);
    K(KP_DOWNARROW);
    K(KP_PGDN);
    K(KP_ENTER);
    K(KP_INS);
    K(KP_DEL);
    K(KP_SLASH);
    K(KP_MINUS);
    K(KP_PLUS);
    K(KP_MULTIPLY);

    K(MOUSE3);

    K(MWHEELUP);
    K(MWHEELDOWN);

#undef K

//
// init ascii keyshift characters
//
    for (i = 0; i < 256; i++)
        keyshift[i] = i;
    for (i = 'a'; i <= 'z'; i++)
        keyshift[i] = i - 'a' + 'A';

    keyshift['1'] = '!';
    keyshift['2'] = '@';
    keyshift['3'] = '#';
    keyshift['4'] = '$';
    keyshift['5'] = '%';
    keyshift['6'] = '^';
    keyshift['7'] = '&';
    keyshift['8'] = '*';
    keyshift['9'] = '(';
    keyshift['0'] = ')';
    keyshift['-'] = '_';
    keyshift['='] = '+';
    keyshift[','] = '<';
    keyshift['.'] = '>';
    keyshift['/'] = '?';
    keyshift[';'] = ':';
    keyshift['\''] = '"';
    keyshift['['] = '{';
    keyshift[']'] = '}';
    keyshift['`'] = '~';
    keyshift['\\'] = '|';

//
// register our functions
//
    Cmd_Register(c_keys);

    // which game's bindings the menu's bind rows show and set: -1 every
    // game's, 0 Quake II's own, 1 Quake III's, 2 Quake's (PER-GAME BINDINGS)
    ui_bind_game = Cvar_Get("ui_bind_game", "-1", 0);
    ui_bind_game->changed = ui_bind_game_changed;

    for (i = 0; i < 256; i++)
        key_down_game[i] = KEY_BINDGAME_NONE;
}

/*
===================
Key_IsInvenBinding

True for the bindings that open the full inventory, which is the key the item
wheel takes over.  "cmd inven" is the same thing spelled out - both forms are
in the wild, and the rerelease's config writes the second.
===================
*/
static bool Key_IsInvenBinding(const char *kb)
{
    if (!kb)
        return false;

    return !Q_stricmp(kb, "inven") || !Q_stricmp(kb, "cmd inven");
}

/*
===================
Key_PadKey

A gamepad button as the key it stands for in the menus and the console: the
d-pad is the arrow keys, A Enter, B Escape and X Backspace - clearing a bind
row (Start is Escape everywhere - Key_Event). 0 = the button itself, which
runs its binding.
===================
*/
static unsigned Key_PadKey(unsigned key)
{
    if (!(cls.key_dest & (KEY_MENU | KEY_CONSOLE)))
        return 0;

    switch (key) {
    case K_PAD_DPAD_UP:     return K_UPARROW;
    case K_PAD_DPAD_DOWN:   return K_DOWNARROW;
    case K_PAD_DPAD_LEFT:   return K_LEFTARROW;
    case K_PAD_DPAD_RIGHT:  return K_RIGHTARROW;
    case K_PAD_A:           return K_ENTER;
    case K_PAD_B:           return K_ESCAPE;
    case K_PAD_X:           return K_BACKSPACE;
    }
    return 0;
}

// what each held pad button was taken for when it went down, kept for its
// release: one pressed in the game and let go in the menu still lets go of
// its binding, and Enter pressed in a menu is not left down in the game
static byte     pad_held[K_PAD_LAST - K_PAD_FIRST + 1];
static byte     pad_as[K_PAD_LAST - K_PAD_FIRST + 1];

/*
===================
Key_Event

Called by the system between frames for both key up and key down events
Should NOT be called during an interrupt!
===================
*/
void Key_Event(unsigned key, bool down, unsigned time)
{
    char    *kb;
    char    cmd[MAX_STRING_CHARS];

    Q_assert(key < 256);

    Com_DDDPrintf("%u: %c%s\n", time,
                  down ? '+' : '-', Key_KeynumToString(key));

    // the pad's Start is Escape, everywhere - like it, never bound
    if (key == K_PAD_START)
        key = K_ESCAPE;

    // hack for menu key binding (it gets the pad's own buttons, to bind them)
    if (key_wait_cb && down && !key_wait_cb(key_wait_arg, key)) {
        return;
    }

    // Doom 3's arcade machine (arcade.c): while its Quake II is played every
    // key is that game's - the pad's as they are - but Escape, which leaves
    // it; and the attack button aimed at its screen starts it
    if (CL_Arcade_KeyEvent(key, down)) {
        return;
    }

    if (key >= K_PAD_FIRST && key <= K_PAD_LAST) {
        const int i = key - K_PAD_FIRST;

        if (down && !pad_held[i]) {
            pad_held[i] = 1;
            pad_as[i] = Key_PadKey(key);
        } else if (!down) {
            pad_held[i] = 0;
        }
        if (pad_as[i])
            key = pad_as[i];
    }

    // update key down and auto-repeat status
    if (down) {
        if (keydown[key] < 255)
            keydown[key]++;
    } else {
        keydown[key] = 0;
    }

    // console key is hardcoded, so the user can never unbind it
    if (!Key_IsDown(K_SHIFT) && (key == '`' || key == '~')) {
        if (keydown[key] == 1) {
            Con_ToggleConsole_f();
        }
        return;
    }

    // Alt+Enter is hardcoded for all systems
    if (Key_IsDown(K_ALT) && key == K_ENTER) {
        if (keydown[key] == 1) {
            VID_ToggleFullscreen();
        }
        return;
    }

    // 'flow edit' (flowedit.c): its panel's buttons, wheel, typed numbers and
    // Escape, before anything of the game's - Doom 3's own keys included
    if (cls.key_dest == KEY_GAME && CL_FlowEditKey(key, down)) {
        return;
    }

    // menu key is hardcoded, so the user can never unbind it
    if (key == K_ESCAPE) {
        if (!down) {
            return;
        }

        // Doom 3's game (doom3.c): Escape skips its cinematic or puts its PDA
        // away; only when there is nothing to put away is it the menu's
        if (cls.key_dest == KEY_GAME && keydown[key] == 1 && CL_D3_Escape()) {
            return;
        }

        // photo mode over the Quake III podium: Escape goes back to its screen
        // (ui/q3sp.c) - the game menu would have replaced it
        if (cls.key_dest == KEY_GAME && UI_SP_PodiumPhoto()) {
            if (keydown[key] == 1)
                UI_SP_PodiumPhotoEnd();
            return;
        }

        // 'mat author' (vkpt/mat_author.c): Escape leaves painting - the renderer
        // takes it only while that is on
        if (cls.key_dest == KEY_GAME && keydown[key] == 1 && R_InterceptKey && R_InterceptKey(key, down)) {
            return;
        }

        if (cls.key_dest == KEY_GAME &&
            cl.frame.ps.stats[STAT_LAYOUTS] &&
            cls.demo.playback == false) {
            if (keydown[key] == 2) {
                // force main menu if escape is held
                UI_OpenMenu(UIMENU_GAME);
            } else if (keydown[key] == 1) {
                // put away help computer / inventory
                CL_ClientCommand("putaway");
            }
            return;
        }

        // ignore autorepeats
        if (keydown[key] > 1) {
            return;
        }

        if (cls.key_dest & KEY_CONSOLE) {
            if (cls.state < ca_active && !(cls.key_dest & KEY_MENU)) {
                UI_OpenMenu(UIMENU_MAIN);
            } else {
                Con_Close(true);
            }
        } else if (cls.key_dest & KEY_MENU) {
            UI_KeyEvent(key, down);
        } else if (cls.key_dest & KEY_MESSAGE) {
            Key_Message(key);
        } else if (cls.state >= ca_active) {
            UI_OpenMenu(UIMENU_GAME);
        } else {
            UI_OpenMenu(UIMENU_MAIN);
        }
        return;
    }

    // Doom 3's game (doom3.c) takes every other key while it has the input
    if (cls.key_dest == KEY_GAME && CL_D3_KeyEvent(key, down)) {
        return;
    }

    // track if any key is down for BUTTON_ANY
    if (down) {
        if (keydown[key] == 1)
            anykeydown++;
    } else {
        anykeydown--;
        if (anykeydown < 0)
            anykeydown = 0;
    }

    // hack for demo freelook in windowed mode
    if (cls.key_dest == KEY_GAME && cls.demo.playback && key == K_SHIFT && keydown[key] <= 1) {
        IN_Activate();
    }

    // skip the rest of the cinematic
    if (cls.key_dest == KEY_GAME && cls.state == ca_cinematic && down) {
        SCR_FinishCinematic();
    }

	if (cls.key_dest == KEY_GAME)
	{
		if(R_InterceptKey(key, down))
			return;
	}

    // the key bound to "pause" (photo mode) on the Quake III postgame screen,
    // which would only have hurried the podium along: photo mode, the screen set
    // aside till it ends (ui/q3sp.c)
    if (cls.key_dest == KEY_MENU && down && keydown[key] == 1 &&
        Key_ActiveBinding(key) && !Q_stricmp(Key_ActiveBinding(key), "pause") &&
        UI_SP_PodiumPhotoStart()) {
        return;
    }

    // The item wheel is HELD open, and the dispatch below cannot do that for
    // it: a binding that does not start with a '+' never sees the key come
    // back up, and an autorepeat while it is down is thrown away before it
    // gets there.  So the key bound to the inventory is read here instead, in
    // the one place that has both edges, and the wheel says whether it took
    // it.  When it did not - wheel switched off, not in the rerelease, dead,
    // watching a demo - the binding runs as it always has and opens the old
    // inventory list.
    if (Key_IsInvenBinding(Key_ActiveBinding(key)) &&
        (cls.key_dest == KEY_GAME || !down)) {
        // Quake 1 under its own progs: the key is Quake's held scoreboard
        // (+showscores), shown while it is down (g_q1vm_game.c)
        if (cl.q1vm[0] && cls.state == ca_active && !cls.demo.playback) {
            if (down && keydown[key] == 1)
                CL_ClientCommand("inven");
            else if (!down)
                CL_ClientCommand("putaway");
            return;
        }
        if (SCR_ItemWheelKey(down, down && keydown[key] > 1))
            return;
    }

//
// if not a consolekey, send to the interpreter no matter what mode is
//
    if ((cls.key_dest == KEY_GAME) ||
        ((cls.key_dest & KEY_CONSOLE) && !Q_IsBitSet(consolekeys, key)) ||
        ((cls.key_dest & KEY_MENU) && (key >= K_F1 && key <= K_F12)) ||
        (!down && Q_IsBitSet(buttondown, key))) {
//
// Key up events only generate commands if the game key binding is a button
// command (leading + sign). These will occur even in console mode, to keep the
// character from continuing an action started before a console switch. Button
// commands include the kenum as a parameter, so multiple downs can be matched
// with ups.
//
        if (!down) {
            // the binding it went down in (PER-GAME BINDINGS)
            kb = Key_BindingIn(key_down_game[key], key);
            key_down_game[key] = KEY_BINDGAME_NONE;
            if (kb && kb[0] == '+') {
                Q_snprintf(cmd, sizeof(cmd), "-%s %i %i\n",
                           kb + 1, key, time);
                Cbuf_AddText(&cmd_buffer, cmd);
            }
            Q_ClearBit(buttondown, key);
            return;
        }

        // ignore autorepeats
        if (keydown[key] > 1) {
            return;
        }

        // generate button up command when released
        Q_SetBit(buttondown, key);

        key_down_game[key] = Key_PlayedGame();
        kb = Key_BindingIn(key_down_game[key], key);
        if (kb && *kb) {
            if (kb[0] == '+') {
                // button commands add keynum and time as a parm
                Q_snprintf(cmd, sizeof(cmd), "%s %i %i\n", kb, key, time);
                Cbuf_AddText(&cmd_buffer, cmd);
            } else {
                Cbuf_AddText(&cmd_buffer, kb);
                Cbuf_AddText(&cmd_buffer, "\n");
            }
        }
        return;
    }

    if (cls.key_dest == KEY_GAME)
        return;

    if (!down) {
        if (cls.key_dest & KEY_MENU)
            UI_KeyEvent(key, down);
        return;     // other subsystems only care about key down events
    }

    if (cls.key_dest & KEY_CONSOLE) {
        Key_Console(key);
    } else if (cls.key_dest & KEY_MENU) {
        UI_KeyEvent(key, down);
    } else if (cls.key_dest & KEY_MESSAGE) {
        Key_Message(key);
    }

    if (Key_IsDown(K_CTRL) || Key_IsDown(K_ALT)) {
        return;
    }

    switch (key) {
    case K_KP_SLASH:
        key = '/';
        break;
    case K_KP_MULTIPLY:
        key = '*';
        break;
    case K_KP_MINUS:
        key = '-';
        break;
    case K_KP_PLUS:
        key = '+';
        break;
    case K_KP_HOME:
        key = '7';
        break;
    case K_KP_UPARROW:
        key = '8';
        break;
    case K_KP_PGUP:
        key = '9';
        break;
    case K_KP_LEFTARROW:
        key = '4';
        break;
    case K_KP_5:
        key = '5';
        break;
    case K_KP_RIGHTARROW:
        key = '6';
        break;
    case K_KP_END:
        key = '1';
        break;
    case K_KP_DOWNARROW:
        key = '2';
        break;
    case K_KP_PGDN:
        key = '3';
        break;
    case K_KP_INS:
        key = '0';
        break;
    case K_KP_DEL:
        key = '.';
        break;
    }

    // if key is printable, generate char events
    if (key < 32 || key >= 127) {
        return;
    }

    if (Key_IsDown(K_SHIFT)) {
        key = keyshift[key];
    }

    if (cls.key_dest & KEY_CONSOLE) {
        Char_Console(key);
    } else if (cls.key_dest & KEY_MENU) {
        UI_CharEvent(key);
    } else if (cls.key_dest & KEY_MESSAGE) {
        Char_Message(key);
    }
}

/*
===================
Key_ClearStates
===================
*/
void Key_ClearStates(void)
{
    int     i;

    // hack for menu key binding
    if (key_wait_cb) {
        key_wait_cb(key_wait_arg, K_ESCAPE);
        key_wait_cb = NULL;
    }

    for (i = 0; i < 256; i++) {
        if (keydown[i])
            Key_Event(i, false, com_eventTime);
    }

    memset(buttondown, 0, sizeof(buttondown));
    memset(pad_held, 0, sizeof(pad_held));
    anykeydown = 0;
}

/*
===================
Key_WaitKey
===================
*/
void Key_WaitKey(keywaitcb_t wait, void *arg)
{
    key_wait_cb = wait;
    key_wait_arg = arg;
}

bool Key_IsWaiting(void)
{
    return key_wait_cb != NULL;
}

