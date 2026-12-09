/*
===============================================================================

THE HUD AT HALF SIZE (Q2RTX, 2026-11-28)

Matt, 2026-11-28: "lets scale down the hud graphics by half so they aren't so
blury looking". The HUD is a GUI of Doom 3's 640 x 480 virtual screen, which
the host stretches over its whole view (d3e_gui.cpp's screen, doom3.c): at
1440 lines, three of them to every virtual one. At half size each part of it
shrinks toward the corner or edge it belongs to - the health to the bottom
left, the ammo to the bottom right, the objective box to the right, the
crosshair to the middle - and the screen is rasterized at twice the virtual
size, so what is drawn smaller keeps its detail.

dhewm3 draws windows that way: fva's widescreen HUD gives a window an anchor
(cstAnchor, inherited by its children) and scales it toward it
(idDeviceContext::CstSetSize) - for GUI files that ask for it, and id's ask
for nothing. Here each top-level window of the HUD and the crosshair GUIs is
given its anchor once the game has them loaded: by name for Doom 3's own HUD
(Resurrection of Evil's has the same windows), by where it is for any other.
d3e_devicecontext.cpp scales anchored windows by d3e_hudScale. Windows that
span the screen (messages, the hit flash, the comments) stay as they are.

Written for Q2RTX; it only uses the engine's GUI classes.

===============================================================================
*/

#include "sys/platform.h"
#include "framework/Common.h"
#include "ui/DeviceContext.h"
#include "ui/Window.h"
#include "ui/UserInterfaceLocal.h"
#include "ui/SimpleWindow.h"

void D3E_AnchorHud( void );			// d3e_main.cpp, each frame

typedef idDeviceContext DC;

// A window's children, the simple ones too: idWindow::GetChild gives only the
// full ones, NULL for a simple one (a crash in the first try, 11-28)
struct WindowChildren : idWindow {
	static idList<drawWin_t> &Of( idWindow *win ) { return static_cast<WindowChildren *>( win )->drawWindows; }
};

static const char *ChildName( const drawWin_t &dw ) {
	return dw.win ? dw.win->GetName() : dw.simp ? dw.simp->name.c_str() : "";
}

static idWinVar *ChildVar( const drawWin_t &dw, const char *var ) {
	return dw.win ? dw.win->GetWinVarByName( var ) : dw.simp ? dw.simp->GetWinVarByName( var ) : NULL;
}

// Doom 3's HUD (guis/hud.gui, base and d3xp) by window name: a trailing '*'
// matches any end. The first match wins.
static const struct {
	const char *	name;
	int				anchor;
} hudWindows[] = {
	// the weapon switch's large icon and name, NPC names: by the crosshair
	{ "WeapIcon*Large",		DC::CST_ANCHOR_CENTER_CENTER },
	{ "WeapName*Large",		DC::CST_ANCHOR_CENTER_CENTER },
	{ "NPCName*",			DC::CST_ANCHOR_CENTER_CENTER },

	// health, armour, stamina, air, radio, pickups, "new PDA" and the
	// location: bottom left
	{ "AirWin",				DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "RadioWin",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "AudioWin",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "ScanLineL",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "BorderBottom",		DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "Border",				DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "Border_1",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "Border_2",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "Stamina",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "StaminaHell",		DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "BgL",				DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "Lines1",				DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "Lines1_1",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "Lines2",				DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "Lines2_1",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "Lines2_2",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "ArmorFlash",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "HealthFlash",		DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "MPHealth*",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "MPArmor*",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "DEAD",				DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "ItemPickup*",		DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "NewPDAVis",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "NewVidVis",			DC::CST_ANCHOR_BOTTOM_LEFT },
	{ "LocationText",		DC::CST_ANCHOR_BOTTOM_LEFT },

	// ammo, weapons, the soul cube: bottom right
	{ "ScanLineLA*",		DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "BorderLA*",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "WeaponFlash",		DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "AmmoFlash*",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "BgLA",				DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "Lines1A",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "Lines1B",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "Lines2A",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "ammovalue*",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "ammoicon*",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "Weapon*",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "WeapReload",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "WeapName",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "WeapIcon*",			DC::CST_ANCHOR_BOTTOM_RIGHT },
	{ "CubePulse*",			DC::CST_ANCHOR_BOTTOM_RIGHT },

	// downloads to the PDA: bottom middle
	{ "PDABox*",			DC::CST_ANCHOR_BOTTOM_CENTER },
	{ "PDAName*",			DC::CST_ANCHOR_BOTTOM_CENTER },
	{ "PDANewMail",			DC::CST_ANCHOR_BOTTOM_CENTER },
	{ "VidBox*",			DC::CST_ANCHOR_BOTTOM_CENTER },
	{ "VidName*",			DC::CST_ANCHOR_BOTTOM_CENTER },

	// the objective box: right; the inventory item that slides in: left
	{ "ObjPopBox*",			DC::CST_ANCHOR_CENTER_RIGHT },
	{ "InvItem",			DC::CST_ANCHOR_CENTER_LEFT },

	// the tip box, the sound meter: top left
	{ "TipPopBox",			DC::CST_ANCHOR_TOP_LEFT },
	{ "BgSOUND",			DC::CST_ANCHOR_TOP_LEFT },
	{ "OverlaySOUND",		DC::CST_ANCHOR_TOP_LEFT },

	// across the screen: as they are
	{ "ViewComments",		DC::CST_ANCHOR_NONE },
	{ "message1*",			DC::CST_ANCHOR_NONE },
	{ "Hits",				DC::CST_ANCHOR_NONE },
};

static bool NameMatches( const char *pattern, const char *name ) {
	const char *star = strchr( pattern, '*' );
	if ( !star ) {
		return !idStr::Icmp( pattern, name );
	}
	const int head = (int)( star - pattern );
	const int tail = (int)strlen( star + 1 );
	const int len = (int)strlen( name );
	return len >= head + tail && !idStr::Icmpn( pattern, name, head ) &&
		   !idStr::Icmp( star + 1, name + len - tail );
}

// a window of another HUD: by where its rect is, in thirds of the screen;
// one as wide as most of it stays as it is
static int AnchorFromRect( const drawWin_t &dw ) {
	idWinRectangle *r = dynamic_cast<idWinRectangle *>( ChildVar( dw, "rect" ) );
	if ( !r ) {
		return DC::CST_ANCHOR_NONE;
	}
	const float x0 = Min( r->x(), r->x() + r->w() ), x1 = Max( r->x(), r->x() + r->w() );
	const float y0 = Min( r->y(), r->y() + r->h() ), y1 = Max( r->y(), r->y() + r->h() );
	if ( x1 - x0 >= 400.0f || y1 - y0 >= 300.0f ) {
		return DC::CST_ANCHOR_NONE;
	}
	const float cx = ( x0 + x1 ) * 0.5f, cy = ( y0 + y1 ) * 0.5f;
	const int col = cx < 640.0f / 3.0f ? 0 : cx > 1280.0f / 3.0f ? 2 : 1;
	const int row = cy < 160.0f ? 0 : cy > 320.0f ? 2 : 1;
	static const int anchors[3][3] = {
		{ DC::CST_ANCHOR_TOP_LEFT, DC::CST_ANCHOR_TOP_CENTER, DC::CST_ANCHOR_TOP_RIGHT },
		{ DC::CST_ANCHOR_CENTER_LEFT, DC::CST_ANCHOR_CENTER_CENTER, DC::CST_ANCHOR_CENTER_RIGHT },
		{ DC::CST_ANCHOR_BOTTOM_LEFT, DC::CST_ANCHOR_BOTTOM_CENTER, DC::CST_ANCHOR_BOTTOM_RIGHT },
	};
	return anchors[row][col];
}

static int HudAnchor( const drawWin_t &dw ) {
	const char *name = ChildName( dw );
	for ( int i = 0; i < (int)( sizeof( hudWindows ) / sizeof( hudWindows[0] ) ); i++ ) {
		if ( NameMatches( hudWindows[i].name, name ) ) {
			return hudWindows[i].anchor;
		}
	}
	return AnchorFromRect( dw );
}

// the GUI's top-level windows given their anchors; false = it had them
// already (a GUI file of its own, or done before)
static bool AnchorGui( idUserInterface *ui, bool crosshair ) {
	idWindow *desktop = static_cast<idUserInterfaceLocal *>( ui )->GetDesktop();
	if ( !desktop ) {
		return false;
	}
	idList<drawWin_t> &children = WindowChildren::Of( desktop );
	const int n = children.Num();
	for ( int i = 0; i < n; i++ ) {
		idWinInt *anchor = dynamic_cast<idWinInt *>( ChildVar( children[i], "cstAnchor" ) );
		if ( anchor && (int)*anchor != DC::CST_ANCHOR_NONE ) {
			return false;
		}
	}
	int anchored = 0;
	for ( int i = 0; i < n; i++ ) {
		const int a = crosshair ? DC::CST_ANCHOR_CENTER_CENTER : HudAnchor( children[i] );
		idWinInt *anchor = dynamic_cast<idWinInt *>( ChildVar( children[i], "cstAnchor" ) );
		if ( anchor && a != DC::CST_ANCHOR_NONE ) {
			*anchor = a;
			anchored++;
		}
	}
	common->Printf( "Doom 3 HUD: %s - %d of %d windows anchored\n", ui->Name(), anchored, n );
	return true;
}

/*
Each frame, before the game's: a look every half second for the HUD and the
crosshair the player has loaded (FindGui adds a reference, which the next
level load clears - the GUI is the player's anyway).
*/
void D3E_AnchorHud( void ) {
	static int last;
	const int now = Sys_Milliseconds();
	if ( last && now - last < 500 && now >= last ) {
		return;
	}
	last = now;
	static const struct {
		const char *	path;
		bool			crosshair;
	} guis[] = {
		{ "guis/hud.gui", false },
		{ "guis/cursor.gui", true },
	};
	for ( int i = 0; i < (int)( sizeof( guis ) / sizeof( guis[0] ) ); i++ ) {
		idUserInterface *ui = uiManager->FindGui( guis[i].path, false, false, true );
		if ( ui ) {
			AnchorGui( ui, guis[i].crosshair );
		}
	}
}

/*
THE ARCADE MACHINE (d3e_main.cpp d3e_arcadePlay; the host's client/arcade.c):
while the player has the cabinet - its game has the keyboard and mouse - Doom
3's crosshair is off over its screen (Matt, 2026-12-09: "Can we hide the doom
cross hair while playing the arcade"). The crosshair GUI's desktop window is
hidden (idWindow::Redraw draws nothing of a hidden window) and shown again
when the player leaves; it is touched only then, so whatever else shows or
hides it is left alone. A level load makes the GUI again, shown: looked for
every half second while playing, as D3E_AnchorHud does.
*/
void D3E_ArcadeCrosshair( bool playing ) {
	static bool hidden;
	static int last;
	const int now = Sys_Milliseconds();
	if ( !playing && !hidden ) {
		return;
	}
	if ( playing && hidden && last && now - last < 500 && now >= last ) {
		return;
	}
	last = now;
	hidden = playing;
	idUserInterface *ui = uiManager->FindGui( "guis/cursor.gui", false, false, true );
	if ( !ui ) {
		return;
	}
	idWindow *desktop = static_cast<idUserInterfaceLocal *>( ui )->GetDesktop();
	idWinBool *visible = desktop ? dynamic_cast<idWinBool *>( desktop->GetWinVarByName( "visible" ) ) : NULL;
	if ( visible ) {
		*visible = !playing;
	}
}
