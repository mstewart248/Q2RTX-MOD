/*
===============================================================================

DOOM 3'S OWN MENUS IN Q2RTX (Q2RTX, 2026-11-28)

Matt, 2026-11-28: "Lets also hook this up to the main menu. When you choose
Doom3 it should bring you into the Doom3 UI with the only options to save,
load or start a new game." Q2RTX's menu opens the session's own main menu
(guis/mainmenu.gui - base's and Resurrection of Evil's have the same
windows): its New Game with the difficulties, its Load Game and Save Game
pages, and OPTIONS - Q2RTX's own options (2026-12-02: OPTIONS IS Q2RTX'S,
below). Every other way on from it is hidden here - MULTIPLAYER (and the
frame drawn round it), RETURN TO GAME (Escape does that, as in Doom 3), MODS,
UPDATES, CREDITS. Out of a game the menu offers New Game and Load Game; in
one, Save Game (in New Game's place, as Doom 3 has it), Load Game and QUIT
CURRENT GAME. EXIT is there in both: it and QUIT CURRENT GAME leave for the
host's attract loop (2026-12-02, THE WAYS OUT, below).

A hidden window draws nothing and takes no events (idWindow::
RouteMouseCoords skips it): its "visible" is held false, and the expression
it had - visible ("gui::inGame" == 0) - is evaluated into it no more
(idRegister::GetFromRegs skips a var whose eval is off). The menu's scripts
only ever move these windows (transition "...::rect"), never show them.

The host learns which of the session's full-screen GUIs is up (d3e_scene_t
menu) and puts the pointer where its own is (d3e_export_t cursor, pushed as
the absolute mouse motion dhewm3 reads while a menu is up: sys/events.cpp
handleMouseGrab). In a window the host's own pointer shows, and Doom 3's is
not drawn (d3e_devicecontext.cpp DrawCursor asks D3E_MenuHidesCursor).

Written for Q2RTX; it only uses the engine's GUI and session classes.

===============================================================================
*/

#include "sys/platform.h"
#include "framework/Common.h"
#include "framework/Game.h"
#include "sound/sound.h"
#include "ui/UserInterface.h"
#include "framework/Session_local.h"
#include "ui/Window.h"
#include "ui/UserInterfaceLocal.h"
#include "ui/SimpleWindow.h"
#include "ui/GuiScript.h"
#include "framework/CmdSystem.h"

#include "doom3/d3engine.h"

void D3E_MenuTrim( void );					// d3e_main.cpp, each frame
void D3E_MenuOpen( bool open );				// d3e_main.cpp, d3e_export_t menu
int D3E_MenuState( int *inGame );			// d3e_scene.cpp, the scene's menu
void D3E_MenuCursorDrawn( bool drawn );		// d3e_main.cpp, d3e_export_t cursor
bool D3E_MenuHidesCursor( void );			// d3e_devicecontext.cpp

// the main menu's windows that are not shown (see above). OPTIONS, bottom
// left, is shown again (2026-12-02, OPTIONS IS Q2RTX'S, below); so are QUIT
// CURRENT GAME and EXIT, which leave for the host's attract loop (2026-12-02,
// THE WAYS OUT, below)
static const char *const hiddenWindows[] = {
	// the bar's third button out of a game (in one it is QUIT CURRENT GAME,
	// StopGameBtnText, which stays)
	"MultiplayerBtnText",
	// the bottom row
	"ReturntoGameBtnText", "ModsBtnText", "UpdatesBtnText", "CreditsBtnText",
};

// the frame round the bar's third button: shown in a game only, round QUIT
// CURRENT GAME (out of one it framed MULTIPLAYER). Its own windows have no
// "visible" of their own to follow the game with
static const char *const inGameWindows[] = {
	"MultiplayerBtnLCorner", "MultiplayerBtnMiddle", "MultiplayerBtnRCorner",
};

/*
THE WAYS OUT (2026-12-02). Matt: "When I went to exit game I started
mc_underground with quake weapons. Exit game in the doom menu should have
restarted the attract mode." QUIT CURRENT GAME's YES ran "exec disconnect":
the game ended, and Quake II stayed on the map that stood in for it, with its
own player and weapons. EXIT's YES ran "quit", which shuts the whole engine
down - it cannot start again without Q2RTX restarting. Both now run
"exec d3e_menuExit" instead (the one string of their scripts changed, in
place, each time the menu is trimmed): Doom 3's own boxes, sounds and keys
are untouched up to that command, which ends a game that is up (as
"disconnect" does), takes EXIT's box down (as its NO does), and counts a way
out the host sees (d3e_scene_t menu_exits): it closes its page and goes back
to its attract loop.
*/
struct MenuWayOut {
	const char *window, *from;
};
static const MenuWayOut wayOuts[] = {
	{ "QOSYesBtnText", "quit" },			// EXIT's YES, in its onTime 400
	{ "QTMYesBtnText", "exec disconnect" },	// QUIT CURRENT GAME's YES, in its onAction
};
#define MENU_WAY_OUT_CMD "exec d3e_menuExit"

static int menuExits;	// the ways out taken (d3e_scene_t menu_exits)

// A window's children, the simple ones too (as d3e_hud.cpp reads them), its
// scripts and its time line
struct MenuWindowChildren : idWindow {
	static idList<drawWin_t> &Of( idWindow *win ) { return static_cast<MenuWindowChildren *>( win )->drawWindows; }
	static idGuiScriptList *Script( idWindow *win, int i ) { return static_cast<MenuWindowChildren *>( win )->scripts[i]; }
	static idList<idTimeLineEvent *> &TimeLine( idWindow *win ) { return static_cast<MenuWindowChildren *>( win )->timeLineEvents; }
};

// a script's parameters and the scripts under its if and else
struct MenuScript : idGuiScript {
	static idList<idGSWinVar> &Parms( idGuiScript *gs ) { return static_cast<MenuScript *>( gs )->parms; }
	static idGuiScriptList *IfList( idGuiScript *gs ) { return static_cast<MenuScript *>( gs )->ifList; }
	static idGuiScriptList *ElseList( idGuiScript *gs ) { return static_cast<MenuScript *>( gs )->elseList; }
};

// a script list's scripts: its one member (GuiScript.h), read in place
static idList<idGuiScript *> &ScriptsOf( idGuiScriptList *list ) {
	return *reinterpret_cast<idList<idGuiScript *> *>( list );
}

// every "set cmd <from>" in the list made "set cmd <to>": the count
static int RetargetCmd( idGuiScriptList *list, const char *from, const char *to ) {
	if ( !list ) {
		return 0;
	}
	int n = 0;
	idList<idGuiScript *> &scripts = ScriptsOf( list );
	for ( int i = 0; i < scripts.Num(); i++ ) {
		idGuiScript *gs = scripts[i];
		if ( !gs ) {
			continue;
		}
		idList<idGSWinVar> &parms = MenuScript::Parms( gs );
		if ( parms.Num() == 2 ) {
			idWinStr *key = dynamic_cast<idWinStr *>( parms[0].var );
			idWinStr *value = dynamic_cast<idWinStr *>( parms[1].var );
			if ( key && value && !idStr::Icmp( *key, "cmd" ) && !idStr::Icmp( *value, from ) ) {
				*value = idStr( to );
				n++;
			}
		}
		n += RetargetCmd( MenuScript::IfList( gs ), from, to );
		n += RetargetCmd( MenuScript::ElseList( gs ), from, to );
	}
	return n;
}

// a way out's window: its scripts and its time line's
static int RetargetWindow( idWindow *win, const char *from ) {
	int n = 0;
	for ( int s = 0; s < idWindow::SCRIPT_COUNT; s++ ) {
		n += RetargetCmd( MenuWindowChildren::Script( win, s ), from, MENU_WAY_OUT_CMD );
	}
	idList<idTimeLineEvent *> &timeLine = MenuWindowChildren::TimeLine( win );
	for ( int t = 0; t < timeLine.Num(); t++ ) {
		if ( timeLine[t] ) {
			n += RetargetCmd( timeLine[t]->event, from, MENU_WAY_OUT_CMD );
		}
	}
	return n;
}

static bool NameIn( const char *name, const char *const *names, int count ) {
	for ( int i = 0; i < count; i++ ) {
		if ( !idStr::Icmp( name, names[i] ) ) {
			return true;
		}
	}
	return false;
}

#define COUNT_OF( a ) ( (int)( sizeof( a ) / sizeof( ( a )[0] ) ) )

typedef struct {
	int hidden;		// hiddenWindows windows held hidden
	int changed;	// of them, ones that were not yet (a desktop the GUI's reload made)
	int ways;		// way-out commands changed
} menuTrim_t;

// a window's "visible" held at a value, its own expression off: whether it was not before
static bool HoldVisible( const drawWin_t &dw, bool shown ) {
	idWinVar *var = dw.win ? dw.win->GetWinVarByName( "visible" ) : dw.simp ? dw.simp->GetWinVarByName( "visible" ) : NULL;
	idWinBool *visible = dynamic_cast<idWinBool *>( var );
	if ( !visible ) {
		return false;
	}
	const bool was = visible->GetEval() || (bool)*visible != shown;
	visible->SetEval( false );
	*visible = shown;
	return was;
}

// every window under win: hiddenWindows hidden for good, inGameWindows shown
// in a game, the ways out's commands changed
static void TrimWindows( idWindow *win, bool inGame, menuTrim_t &t ) {
	idList<drawWin_t> &children = MenuWindowChildren::Of( win );
	for ( int i = 0; i < children.Num(); i++ ) {
		const drawWin_t &dw = children[i];
		const char *name = dw.win ? dw.win->GetName() : dw.simp ? dw.simp->name.c_str() : "";
		if ( NameIn( name, hiddenWindows, COUNT_OF( hiddenWindows ) ) ) {
			t.hidden++;
			if ( HoldVisible( dw, false ) ) {
				t.changed++;
			}
			continue;
		}
		if ( NameIn( name, inGameWindows, COUNT_OF( inGameWindows ) ) ) {
			HoldVisible( dw, inGame );
			continue;
		}
		if ( !dw.win ) {
			continue;
		}
		for ( int w = 0; w < COUNT_OF( wayOuts ); w++ ) {
			if ( !idStr::Icmp( name, wayOuts[w].window ) ) {
				t.ways += RetargetWindow( dw.win, wayOuts[w].from );
			}
		}
		TrimWindows( dw.win, inGame, t );
	}
}

static void MenuExit_f( const idCmdArgs &args );

static idWindow *trimmedDesktop;	// the desktop trimmed last
static bool trimmedShown;			// the main menu up then
static int trimmedInGame = -1;		// "gui::inGame" then

// the main menu's desktop, now: trimmed
static void TrimNow( idWindow *desktop, int inGame ) {
	menuTrim_t t = { 0, 0, 0 };
	TrimWindows( desktop, inGame == 1, t );
	trimmedDesktop = desktop;
	trimmedInGame = inGame;
	if ( t.changed || t.ways ) {
		common->Printf( "Doom 3 main menu: %d of %d windows hidden (New Game, Load Game, Save Game, Quit Current Game, Exit stay); %d way(s) out to the host\n",
						t.hidden, COUNT_OF( hiddenWindows ), t.ways );
	}
}

/*
Each frame, before the engine's (and when the menu is opened): the main menu
the session has - one GUI for the engine's life - trimmed. Every map load
reloads all of the GUIs (Session.cpp ExecuteMapChange: uiManager->Reload(
true)), which builds the menu's windows anew, the hidden ones shown again:
Matt, 2026-12-02, "I got into multiplayer menus and I couldn't get out" -
MULTIPLAYER and EXIT were back after the first map. So it is trimmed again
whenever its desktop is another, when it comes up (a new one at the same
address), and when a game starts or ends under it (the frame of QUIT CURRENT
GAME).
*/
void D3E_MenuTrim( void ) {
	static bool registered;
	if ( !registered && cmdSystem ) {
		cmdSystem->AddCommand( "d3e_menuExit", MenuExit_f, CMD_FL_SYSTEM,
							   "Q2RTX: leave the game from the main menu (its QUIT CURRENT GAME and EXIT)" );
		registered = true;
	}
	idUserInterface *ui = sessLocal.guiMainMenu;
	if ( !ui ) {
		return;
	}
	idWindow *desktop = static_cast<idUserInterfaceLocal *>( ui )->GetDesktop();
	if ( !desktop ) {
		return;
	}
	const bool shown = sessLocal.guiActive == ui || ( sessLocal.guiActive && sessLocal.guiActive == sessLocal.guiMsg && sessLocal.guiMsgRestore == ui );
	const int inGame = ui->State().GetInt( "inGame" );
	if ( desktop != trimmedDesktop || ( shown && !trimmedShown ) || inGame != trimmedInGame ) {
		TrimNow( desktop, inGame );
	}
	trimmedShown = shown;
}

/*
THE WAYS OUT's command (above): a game up ended as QUIT CURRENT GAME's own
"disconnect" ends it (Session.cpp Session_Disconnect_f - its main menu stays
up, out of a game); EXIT's question box taken down as its NO does; the way
out counted for the host.
*/
static void MenuExit_f( const idCmdArgs &args ) {
	if ( sessLocal.mapSpawned ) {
		cmdSystem->BufferCommandText( CMD_EXEC_NOW, "disconnect" );
	}
	idUserInterface *ui = sessLocal.guiMainMenu;
	idWindow *desktop = ui ? static_cast<idUserInterfaceLocal *>( ui )->GetDesktop() : NULL;
	if ( desktop ) {
		drawWin_t *box = desktop->FindChildByName( "QOS" );
		idWinBool *up = box && box->win ? dynamic_cast<idWinBool *>( box->win->GetWinVarByName( "visible" ) ) : NULL;
		drawWin_t *down = desktop->FindChildByName( "AnimQOSDown" );
		if ( up && *up && down && down->win ) {
			down->win->ResetTime( 0 );
			down->win->EvalRegs( -1, true );
		}
		TrimNow( desktop, ui->State().GetInt( "inGame" ) );
	}
	menuExits++;
	common->Printf( "Doom 3: left from its main menu (%s) - the host goes back to its attract loop\n",
					desktop ? "Quit Current Game or Exit" : "no menu" );
}

// the ways out taken (d3e_scene.cpp, d3e_scene_t menu_exits)
int D3E_MenuExits( void ) {
	return menuExits;
}

void D3E_MenuOpen( bool open ) {
	if ( open ) {
		D3E_MenuTrim();
		sessLocal.StartMenu();		// returns at once if it is up
		// its sounds play: the host's pause (d3e_pause) may have been left on
		// this world when a map took the engine away from the menu
		if ( sessLocal.menuSoundWorld && sessLocal.menuSoundWorld->IsPaused() ) {
			sessLocal.menuSoundWorld->UnPause();
		}
		D3E_MenuTrim();				// up now: trimmed before it is drawn
		return;
	}
	// back to the game: as the menu's own "close" does (Session_menu.cpp)
	if ( sessLocal.guiActive == sessLocal.guiMainMenu && sessLocal.mapSpawned ) {
		sessLocal.ExitMenu();
	}
}

int D3E_MenuState( int *inGame ) {
	*inGame = sessLocal.mapSpawned ? 1 : 0;
	const idUserInterface *gui = sessLocal.guiActive;
	if ( !gui ) {
		return D3E_MENU_NONE;
	}
	if ( gui == sessLocal.guiMainMenu || ( gui == sessLocal.guiMsg && sessLocal.guiMsgRestore == sessLocal.guiMainMenu ) ) {
		return D3E_MENU_MAIN;
	}
	return D3E_MENU_OTHER;
}

/*
OPTIONS IS Q2RTX'S (2026-12-02). Matt: "Just have the options menu option in
the doom3 menu open the regular options menu." The main menu's OPTIONS button
(OptionsBtnText, bottom left, its frame round it) is shown again; a click on
it is the host's, which opens its own options instead (d3e_export_t
menu_button). Doom 3's options page is never reached: the button's onAction,
which slides it in, only runs for a click the GUI is given.
*/
int D3E_MenuButtonAt( float x, float y ) {
	if ( !sessLocal.guiMainMenu || sessLocal.guiActive != sessLocal.guiMainMenu ) {
		return D3E_MENU_BUTTON_NONE;
	}
	idUserInterfaceLocal *ui = static_cast<idUserInterfaceLocal *>( sessLocal.guiMainMenu );
	idWindow *desktop = ui->GetDesktop();
	drawWin_t *dw = desktop ? desktop->FindChildByName( "OptionsBtnText" ) : NULL;
	if ( !dw || !dw->win ) {
		return D3E_MENU_BUTTON_NONE;
	}
	idWinBool *visible = dynamic_cast<idWinBool *>( dw->win->GetWinVarByName( "visible" ) );
	if ( ( visible && !*visible ) || !dw->win->Contains( x, y ) ) {
		return D3E_MENU_BUTTON_NONE;
	}
	return D3E_MENU_BUTTON_OPTIONS;
}

static bool cursorDrawn = true;

void D3E_MenuCursorDrawn( bool drawn ) {
	cursorDrawn = drawn;
}

// the pointer of a session menu, which the host's own stands in for
bool D3E_MenuHidesCursor( void ) {
	return !cursorDrawn && sessLocal.guiActive != NULL;
}
