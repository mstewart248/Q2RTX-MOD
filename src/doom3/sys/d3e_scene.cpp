/*
===========================================================================

Doom 3 GPL Source Code
Copyright (C) 1999-2011 id Software LLC, a ZeniMax Media company.

This file is part of the Doom 3 GPL Source Code ("Doom 3 Source Code").

Doom 3 Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Doom 3 Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Doom 3 Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the Doom 3 Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the Doom 3 Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

/*
THE SCENE EXPORT (Q2RTX, 2026-11-27)

The renderer's front end runs as it always did - portal flow from the view,
the entity callbacks that pose the animated models, GUIs, particles - and
hands its view definitions to the back end (d3e_backend.cpp, dhewm3's
tr_backend.cpp with the drawing taken out). D3E_CaptureView is that back
end now: it keeps the player's view and a list of every entity in the
render world, which the host draws with its own renderer (inc/doom3/
d3engine.h, d3e_scene_t).

It runs inside the frame, before R_ToggleSmpFrame frees the frame's memory,
so everything is copied into lists of our own.
*/

#include "sys/platform.h"
#include "idlib/geometry/JointTransform.h"
#include "framework/DeclSkin.h"
#include "framework/DeclParticle.h"	// a model's deform particles (version 17)
#include "idlib/containers/BinSearch.h"	// particles over a surface by area (PARTICLES OUT OF VIEW)
#include "framework/DeclEntityDef.h"	// the smoke system's decls: the defs' smoke_* keys (version 21)
#include "renderer/RenderWorld_local.h"
#include "renderer/VertexCache.h"		// vertCache_t: a deformed surface's vertices (version 14)
#include "renderer/tr_local.h"
#include "sound/sound.h"			// idSoundEmitter::CurrentAmplitude: a light's sound (version 13)

#include "framework/Game.h"			// gameEdit: the map's entities (BREAKABLE GLASS)

#include "doom3/d3engine.h"

void D3E_BeginScene( void );
const d3e_scene_t *D3E_GetScene( void );
void D3E_CaptureView( const viewDef_t *viewDef );
void D3E_GuiBeginFrame( void );								// d3e_gui.cpp
void D3E_GetGuis( int *num, const d3e_gui_t **guis );
void D3E_GetScreen( const unsigned char **rgba, int *width, int *height, int *serial, int *frame, int *covered );	// d3e_gui.cpp
int D3E_SceneFrame( void );
int D3E_MenuState( int *inGame );								// d3e_menu.cpp
int D3E_MenuExits( void );										// d3e_menu.cpp

static d3e_scene_t			scene;
static bool					sceneViewTaken;
static idList<d3e_entity_t>	sceneEntities;
static idList<float>		sceneJoints;
static idList<char>			sceneText;
static idList<int>			sceneJointOffsets;	// per entity, into sceneJoints (-1 none)
static idList<int>			sceneTextOffsets;	// per entity, 3 each: model, skin, shader (-1 none)
static idList<byte>			inViewByIndex;
static idList<d3e_light_t>	sceneLights;
static idList<d3e_light_sound_t>	sceneLightSounds;
static idList<d3e_spectrum_light_t>	sceneSpectrumLights;
static idList<d3e_world_light_t>	sceneWorldLights;
static char					sceneMap[256];

static int AddText( const char *s ) {
	if ( !s || !s[0] ) {
		return -1;
	}
	int at = sceneText.Num();
	int len = (int)strlen( s ) + 1;
	sceneText.SetNum( at + len, false );
	memcpy( sceneText.Ptr() + at, s, len );
	return at;
}

void D3E_BeginScene( void ) {
	sceneViewTaken = false;
	D3E_GuiBeginFrame();
	// the 2D over the view, whether there is a view or not (the PDA)
	D3E_GetScreen( &scene.screen_rgba, &scene.screen_width, &scene.screen_height, &scene.screen_serial,
				   &scene.screen_frame, &scene.screen_covered );
}

const d3e_scene_t *D3E_GetScene( void ) {
	// the session's menu as the frame left it (API version 10)
	scene.menu = D3E_MenuState( &scene.in_game );
	// the ways out of its main menu taken (API version 24)
	scene.menu_exits = D3E_MenuExits();
	return &scene;
}

// the last view's frame (d3e_gui.cpp: what frame the screen's 2D is of)
int D3E_SceneFrame( void ) {
	return scene.frame;
}

// the player's view angles and the axes that follow the mouse, after a tic
// (API version 27; d3e_main.cpp LOOK AHEAD)
// how long after its tic was due the frame that made the scene was done (API 28)
void D3E_SetSceneLate( float ms ) {
	scene.late_ms = ms;
}

void D3E_SetLook( int look, const float angles[3], const double taken[2] ) {
	scene.look = look;
	for ( int i = 0; i < 3; i++ ) {
		scene.view_angles[i] = angles[i];
	}
	// the motion the tics had taken by now (API 29)
	scene.look_taken[0] = taken[0];
	scene.look_taken[1] = taken[1];
}

static void CopyAxis( float out[3][3], const idMat3 &axis ) {
	for ( int i = 0; i < 3; i++ ) {
		for ( int j = 0; j < 3; j++ ) {
			out[i][j] = axis[i][j];
		}
	}
}

static int ModelKind( const idRenderModel *model ) {
	const char *name = model->Name();
	const char *ext = strrchr( name, '.' );

	if ( ext && !idStr::Icmp( ext, ".md5mesh" ) ) {
		return D3E_MODEL_MD5;
	}
	if ( ext && !idStr::Icmp( ext, ".prt" ) ) {
		return D3E_MODEL_PARTICLE;
	}
	if ( model->IsDynamicModel() == DM_STATIC ) {
		return D3E_MODEL_STATIC;
	}
	return D3E_MODEL_OTHER;
}

static void CopyView( d3e_view_t *out, const renderView_t &rv ) {
	out->origin[0] = rv.vieworg[0];
	out->origin[1] = rv.vieworg[1];
	out->origin[2] = rv.vieworg[2];
	CopyAxis( out->axis, rv.viewaxis );
	out->fov_x = rv.fov_x;
	out->fov_y = rv.fov_y;
	out->time = rv.time;
	out->view_id = rv.viewID;
}

/*
===============================================================================

PICTURES OF A VIEW (API version 9, d3engine.h d3e_shot_t)

CaptureRenderToFile (d3e_rendersystem.cpp) runs the back end on the views
queued for the file between D3E_ShotBegin and D3E_ShotEnd: the first 3D one
is the picture's, kept here rather than taken as the player's view. The file
gets a black picture at once - the one the null GL used to leave was whatever
its buffer's memory held - and the request waits in the scene for the host.

===============================================================================
*/

struct pendingShot_t {
	int			id;
	idStr		path;
	idStr		map;		// the render world's, when it was asked for
	d3e_view_t	view;
	int			width, height;
};

static bool						shotCapturing;
static bool						shotViewTaken;
static d3e_view_t				shotView;
static idStr					shotMap;
static idList<pendingShot_t>	pendingShots;
static idList<d3e_shot_t>		exportShots;
static int						nextShotId;

void D3E_GuiForgetImage( const char *path );	// d3e_gui.cpp

// the scene's list, again from pendingShots (which may have moved in memory)
static void ExportShots( void ) {
	exportShots.SetNum( pendingShots.Num(), false );
	for ( int i = 0; i < pendingShots.Num(); i++ ) {
		d3e_shot_t &s = exportShots[i];
		s.id = pendingShots[i].id;
		s.path = pendingShots[i].path.c_str();
		s.view = pendingShots[i].view;
		s.width = pendingShots[i].width;
		s.height = pendingShots[i].height;
	}
	scene.num_shots = exportShots.Num();
	scene.shots = exportShots.Num() ? exportShots.Ptr() : NULL;
}

void D3E_ShotBegin( void ) {
	shotCapturing = true;
	shotViewTaken = false;
}

void D3E_ShotEnd( const char *fileName, int width, int height ) {
	shotCapturing = false;
	if ( !fileName || !fileName[0] || width <= 0 || height <= 0 ) {
		return;
	}

	// black until the host's picture comes
	const int bytes = width * height * 4;
	byte *black = (byte *)Mem_ClearedAlloc( bytes );
	for ( int i = 3; i < bytes; i += 4 ) {
		black[i] = 255;
	}
	R_WriteTGA( fileName, black, width, height );
	Mem_Free( black );
	D3E_GuiForgetImage( fileName );

	if ( !shotViewTaken ) {
		return;
	}
	pendingShot_t *s = NULL;
	for ( int i = 0; i < pendingShots.Num(); i++ ) {
		if ( !pendingShots[i].path.Icmp( fileName ) ) {
			s = &pendingShots[i];
			break;
		}
	}
	if ( !s ) {
		s = &pendingShots.Alloc();
	}
	s->id = ++nextShotId;
	s->path = fileName;
	s->map = shotMap;
	s->view = shotView;
	s->width = width;
	s->height = height;
	ExportShots();
}

// d3e_export_t shot_done
void D3E_ShotDone( int id, const unsigned char *rgba, int width, int height ) {
	for ( int i = 0; i < pendingShots.Num(); i++ ) {
		if ( pendingShots[i].id != id ) {
			continue;
		}
		if ( rgba && width > 0 && height > 0 ) {
			R_WriteTGA( pendingShots[i].path.c_str(), rgba, width, height );
			D3E_GuiForgetImage( pendingShots[i].path.c_str() );
		}
		pendingShots.RemoveIndex( i );
		ExportShots();
		return;
	}
}

/*
===============================================================================

EFFECTS (API version 11, d3engine.h d3e_quad_t)

Matt, 2026-11-28: "Also we are missing bullet impacts and bullet hole
decales". The host draws the models it loads; what Doom 3 makes as it goes
it never had:

PARTICLES. A bullet's impact is the bullet itself turned into a particle
system where it hit (game/Projectile.cpp Explode: model_smokespark,
bulletsmokeandspark.prt - smoke, a flash, on stone and metal), and smoke
trails and puffs are the game's smoke system (game/SmokeParticles.cpp: one
render entity, "_SmokeParticle_Snapshot_", whose model it fills each frame).
The front end made their quads for this view (idRenderModelPrt::
InstantiateDynamicModel, the smoke system's callback: four vertices a
particle); they are taken from the view's draw surfaces, model space to
world, their corners in the order of their s and t, at the colour the
material's stage and the quad's vertex colour give it.

DECALS. The game projects them (game/Game_local.cpp ProjectDecal: a square
"depth" beyond the surface, projected parallel back through it from as far in
front), and the renderer cuts them onto every surface in the way - geometry
in many pieces, of every decal of a material together. So the projections
are kept instead: the game's render world is ours (D3E_RenderWorld, made by
d3e_rendersystem.cpp AllocRenderWorld), and it notes each square before
Doom 3 projects it. Each is exported on the surface it hit for as long as
its material's decalInfo keeps it, at that colour (decalInfo's start to end
over its fade), times the stage's own.

The host draws both with its sprite pass (Q2RTX vkpt transparency.c), which
does an added light, a blend by alpha, and darkening - the bullet holes'
GL_ZERO, GL_ONE_MINUS_SRC_COLOR. Other blends (a filter, a modulate) are not
exported, nor images made by a program.

===============================================================================
*/

#define D3E_MAX_QUADS	6144		// of the host's sprite pass's 8192 (Q2RTX MAX_ENTITIES)
#define D3E_MAX_DECALS	1024		// kept projections; the oldest goes first
#define D3E_DECAL_LIFT	0.25f		// how far off the surface a decal is laid
// ... and each stage drawn after another this much further: a plasma scorch's
// glow (its second stage) was laid on its dark mark exactly, and the host's
// rays found one or the other at random - the glow flickered in and out of
// the black, "z fighting" (Matt, 2026-11-28)
#define D3E_DECAL_STAGE_LIFT	0.15f

struct d3eDecal_t {
	const idRenderWorldLocal	*world;		// NULL: free
	const idMaterial			*material;
	idVec3						corner[4];	// the winding's, on the surface: (s, t) (1, 1) (0, 1) (0, 0) (1, 0)
	idVec3						out;		// off the surface, toward where it was projected from (unit)
	int							startTime;
};

static d3eDecal_t				decals[D3E_MAX_DECALS];
static int						decalNext;
static idList<const idMaterial *>	decalMaterials;	// every material the game has projected (CaptureDecalTris)
static idList<d3e_quad_t>		sceneQuads;
static idList<char>				quadText;
static idList<int>				quadTextOffsets;	// per quad, into quadText (fixed up at the end)
static idList<int>				quadSystemOffsets;	// per quad, its system's name in quadText
static idList<int>				quadMaskOffsets;	// per quad, a heat haze's mask image in quadText
static idList<float>			quadRegisters;
static int						quadsSkipped;		// blends or images the host cannot draw
static int						deformsLost;		// deformed surfaces whose vertices were nowhere (counted for good)

const byte *D3E_NullGLStream( GLuint name, size_t *size );	// d3e_nullgl.cpp

static void ForgetDecals( const idRenderWorldLocal *world ) {
	for ( int i = 0; i < D3E_MAX_DECALS; i++ ) {
		if ( decals[i].world == world ) {
			decals[i].world = NULL;
		}
	}
}

// a projection the game made (ProjectDecalOntoWorld's arguments)
static void NoteDecal( const idRenderWorldLocal *world, const idFixedWinding &winding, const idVec3 &projectionOrigin,
					   bool parallel, const idMaterial *material, int startTime ) {
	if ( !material ) {
		return;
	}
	decalMaterials.AddUnique( material );
	if ( winding.GetNumPoints() != 4 ) {
		return;
	}
	idVec3 center( 0, 0, 0 );
	for ( int i = 0; i < 4; i++ ) {
		center += winding[i].ToVec3();
	}
	center *= 0.25f;
	idVec3 toward = projectionOrigin - center;	// from the square back to where it is projected from
	if ( toward.Normalize() < 0.001f ) {
		return;
	}
	// the surface: half way back to a parallel projection's origin (Game_local.cpp
	// ProjectDecal puts the two "depth" either side of the point it hit); a point
	// projection's square is left where it is
	const idVec3 shift = parallel ? ( projectionOrigin - center ) * 0.5f + toward * D3E_DECAL_LIFT
								  : toward * D3E_DECAL_LIFT;
	d3eDecal_t &d = decals[decalNext];
	decalNext = ( decalNext + 1 ) % D3E_MAX_DECALS;
	d.world = world;
	d.material = material;
	d.out = toward;
	d.startTime = startTime;
	for ( int i = 0; i < 4; i++ ) {
		d.corner[i] = winding[i].ToVec3() + shift;
	}
}

static void ForgetSmokeDepthHacks( void );

/*
The game's render world, noting the decals the game projects (EFFECTS). Doom 3
loads each map into the same world (InitFromMap), so a map's decals are let go
of there.
*/
class D3E_RenderWorld : public idRenderWorldLocal {
public:
	virtual					~D3E_RenderWorld() {
		ForgetDecals( this );
	}
	virtual bool			InitFromMap( const char *mapName ) {
		ForgetDecals( this );
		ForgetSmokeDepthHacks();	// A PARTICLE'S DEPTH HACK: a map's own defs
		return idRenderWorldLocal::InitFromMap( mapName );
	}
	virtual void			ProjectDecalOntoWorld( const idFixedWinding &winding, const idVec3 &projectionOrigin, const bool parallel,
												   const float fadeDepth, const idMaterial *material, const int startTime ) {
		NoteDecal( this, winding, projectionOrigin, parallel, material, startTime );
		idRenderWorldLocal::ProjectDecalOntoWorld( winding, projectionOrigin, parallel, fadeDepth, material, startTime );
	}
};

idRenderWorldLocal *D3E_NewRenderWorld( void ) {
	return new D3E_RenderWorld;
}

/*
How a material's stage is drawn as a quad (version 14: any stage, not only the
first) - its image, its blend (D3E_QUAD_*) and colour (from regs, the
material's registers evaluated), whether the vertex colour multiplies it (1),
inverted (-1), or not (0), and its texture matrix.

A scorch's dark mark (textures/decals/ballburn_plasma, the plasma gun's) is
GL_ZERO, GL_ONE_MINUS_SRC_ALPHA on makealpha(<image>): what is under it is
darkened by the alpha makealpha made from the image's brightness - the host's
darkening by brightness, on the image itself, at the stage's alpha
(darkenByAlpha). It was dropped, and the scorch with it, glow and all.
*/
struct quadStage_t {
	idStr		image;
	int			blend;
	float		color[4];
	int			vertexColor;
	bool		darkenByAlpha;	// darkened by the colour's alpha, not its rgb
	bool		clamp;			// the image clamped, not repeated
	bool		hasMatrix;
	float		matrix[6];		// s' = m0 s + m1 t + m2, t' = m3 s + m4 t + m5 (tr_render.cpp RB_GetShaderTextureMatrix)
	idStr		mask;			// D3E_QUAD_HAZE: its mask image ("" none)
	float		haze[4];		// D3E_QUAD_HAZE: scroll s, scroll t, magnitude, 0
};

// a name as the host loads it: no extension, forward slashes; false for one
// made, not read (_currentRender, makeintensity(...))
static bool QuadImageName( const idImage *im, idStr &out ) {
	if ( !im || im->imgName.Length() == 0 || im->imgName[0] == '_' || im->imgName.Find( '(' ) >= 0 ) {
		return false;
	}
	out = im->imgName;
	out.StripFileExtension();
	out.BackSlashesToSlashes();
	return true;
}

/*
HEAT HAZE (version 20). Matt, 2026-11-29: "Doom3 has an effect that shows
something is hot if the air around is kind of wavy. Could we re-implement that
effect with the path tracer?", "I was thinking bending the primary rays".
Doom 3 draws it with a program (heatHaze.vfp, heatHazeWithMask.vfp,
heatHazeWithMaskAndVertex.vfp: textures/sfx/vp1, vp1particle, the hangar
hose's vp1particle2): _currentRender (fragmentMap 0) read again shifted by a
normal map (fragmentMap 1) scrolled by vertexParm 0, times a mask (fragmentMap
2), times vertexParm 1. Such a stage was left out; now it is a quad of its own
(D3E_QUAD_HAZE) for the host to bend its rays through. Any other program stage
is still left out.
*/
static int HazeStageAt( const newShaderStage_t *ns, const float *regs, quadStage_t &out ) {
	if ( ns->numFragmentProgramImages < 2 || !ns->fragmentProgramImages[0] ||
		 idStr::Icmp( ns->fragmentProgramImages[0]->imgName, "_currentRender" ) ) {
		return 0;
	}
	if ( !QuadImageName( ns->fragmentProgramImages[1], out.image ) ) {
		return -1;
	}
	out.mask = "";
	if ( ns->numFragmentProgramImages >= 3 && !QuadImageName( ns->fragmentProgramImages[2], out.mask ) ) {
		out.mask = "";
	}
	out.blend = D3E_QUAD_HAZE;
	for ( int c = 0; c < 4; c++ ) {
		out.color[c] = 1.0f;
		out.haze[c] = 0.0f;
	}
	if ( ns->numVertexParms >= 1 ) {
		out.haze[0] = regs[ns->vertexParms[0][0]];
		out.haze[1] = regs[ns->vertexParms[0][1]];
		// as the back end keeps a scroll from growing without end
		for ( int k = 0; k < 2; k++ ) {
			out.haze[k] -= (int)out.haze[k];
		}
	}
	out.haze[2] = ns->numVertexParms >= 2 ? regs[ns->vertexParms[1][0]] : 1.0f;
	out.vertexColor = 0;
	out.darkenByAlpha = false;
	out.clamp = false;
	out.hasMatrix = false;
	return out.haze[2] > 0.0f ? 1 : 0;
}

// stage i: 1 drawn as a quad (out filled); 0 not drawn now (off, lit, nothing
// to draw); -1 drawn, but not as the host can. filter: a multiply of what is
// behind (GL_DST_COLOR, GL_ZERO) is D3E_QUAD_FILTER - a wound's (version 21);
// for the rest it is still left out
static int QuadStageAt( const idMaterial *material, const float *regs, int i, quadStage_t &out, bool filter = false ) {
	const shaderStage_t *stage = material->GetStage( i );
	if ( !regs[stage->conditionRegister] || stage->lighting != SL_AMBIENT ) {
		return 0;
	}
	if ( stage->newStage ) {
		return HazeStageAt( stage->newStage, regs, out );
	}
	out.mask = "";
	out.haze[0] = out.haze[1] = out.haze[2] = out.haze[3] = 0.0f;
	const int src = stage->drawStateBits & GLS_SRCBLEND_BITS;
	const int dst = stage->drawStateBits & GLS_DSTBLEND_BITS;
	if ( src == GLS_SRCBLEND_ZERO && dst == GLS_DSTBLEND_ONE ) {
		return 0;		// draws nothing
	}
	for ( int c = 0; c < 4; c++ ) {
		out.color[c] = regs[stage->color.registers[c]];
	}
	out.darkenByAlpha = false;
	if ( src == GLS_SRCBLEND_ONE && dst == GLS_DSTBLEND_ONE ) {
		out.blend = D3E_QUAD_ADD;
	} else if ( src == GLS_SRCBLEND_SRC_ALPHA && dst == GLS_DSTBLEND_ONE ) {
		out.blend = D3E_QUAD_ADD;		// its alpha only scales what it adds (below)
	} else if ( ( src == GLS_SRCBLEND_SRC_ALPHA || src == GLS_SRCBLEND_ONE ) && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) {
		out.blend = D3E_QUAD_BLEND;
	} else if ( src == GLS_SRCBLEND_ZERO && dst == GLS_DSTBLEND_ONE_MINUS_SRC_COLOR ) {
		out.blend = D3E_QUAD_DARKEN;
	} else if ( src == GLS_SRCBLEND_ZERO && dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) {
		out.blend = D3E_QUAD_DARKEN;
		out.darkenByAlpha = true;		// only on makealpha(): below
	} else if ( filter && ( ( src == GLS_SRCBLEND_DST_COLOR && dst == GLS_DSTBLEND_ZERO ) ||
							( src == GLS_SRCBLEND_ZERO && dst == GLS_DSTBLEND_SRC_COLOR ) ) ) {
		out.blend = D3E_QUAD_FILTER;
	} else {
		return -1;
	}
	out.vertexColor = stage->vertexColor == SVC_MODULATE ? 1 : stage->vertexColor == SVC_INVERSE_MODULATE ? -1 : 0;
	if ( src == GLS_SRCBLEND_SRC_ALPHA && dst == GLS_DSTBLEND_ONE ) {
		out.vertexColor = out.vertexColor ? out.vertexColor * 2 : 0;	// 2, -2: the alpha into the colour too
	}
	const idImage *im = stage->texture.image;
	if ( !im || stage->texture.cinematic ) {
		return -1;
	}
	out.image = im->imgName;
	if ( out.darkenByAlpha ) {
		// makealpha(<image>): its alpha is the image's brightness, which is
		// what the host darkens by
		if ( out.image.Icmpn( "makealpha(", 10 ) || out.image.Length() < 12 || out.image[out.image.Length() - 1] != ')' ) {
			return -1;
		}
		out.image = out.image.Mid( 10, out.image.Length() - 11 );
		// the parser keeps a space after the bracket: "makealpha( textures/
		// decals/plasma_burn.tga)" - the plasma scorch's dark mark loaded as
		// " textures/..." and was never drawn (11-28)
		out.image.StripLeading( ' ' );
		out.image.StripTrailingWhitespace();
	}
	if ( !out.image.Length() || out.image[0] == '_' || out.image.Find( '(' ) >= 0 ) {
		return -1;		// made, not read: _white, makeintensity(...)
	}
	out.image.StripFileExtension();
	out.image.BackSlashesToSlashes();
	out.clamp = im->repeat != TR_REPEAT;
	out.hasMatrix = stage->texture.hasMatrix;
	if ( out.hasMatrix ) {
		const int ( *m )[3] = stage->texture.matrix;
		out.matrix[0] = regs[m[0][0]];
		out.matrix[1] = regs[m[0][1]];
		out.matrix[2] = regs[m[0][2]];
		out.matrix[3] = regs[m[1][0]];
		out.matrix[4] = regs[m[1][1]];
		out.matrix[5] = regs[m[1][2]];
		// as the back end keeps a scroll from growing without end
		for ( int k = 2; k < 6; k += 3 ) {
			if ( out.matrix[k] < -40 || out.matrix[k] > 40 ) {
				out.matrix[k] -= (int)out.matrix[k];
			}
		}
	}
	return 1;
}

// the stage's texture coordinates of four corners' own (s, t); a repeated
// image's brought near 0..1 by whole repeats, which change nothing drawn
static void QuadStageST( const quadStage_t &qs, const float raw[4][2], float st[4][2] ) {
	for ( int k = 0; k < 4; k++ ) {
		const float s = raw[k][0], t = raw[k][1];
		if ( qs.hasMatrix ) {
			st[k][0] = qs.matrix[0] * s + qs.matrix[1] * t + qs.matrix[2];
			st[k][1] = qs.matrix[3] * s + qs.matrix[4] * t + qs.matrix[5];
		} else {
			st[k][0] = s;
			st[k][1] = t;
		}
	}
	if ( qs.clamp ) {
		return;
	}
	for ( int c = 0; c < 2; c++ ) {
		const float lo = idMath::Floor( Min( Min( st[0][c], st[1][c] ), Min( st[2][c], st[3][c] ) ) );
		for ( int k = 0; k < 4; k++ ) {
			st[k][c] -= lo;
		}
	}
}

// the colour of a stage's quad: the stage's times the vertex colour (vc) as the
// stage takes it; a darkening by alpha darkens by that alpha
static void QuadStageColor( const quadStage_t &qs, const float vc_in[4], float color[4] ) {
	for ( int c = 0; c < 4; c++ ) {
		float vc = vc_in[c];
		if ( qs.vertexColor < 0 ) {
			vc = 1.0f - vc;
		}
		color[c] = qs.color[c] * ( qs.vertexColor ? vc : 1.0f );
	}
	if ( qs.vertexColor == 2 || qs.vertexColor == -2 ) {
		for ( int c = 0; c < 3; c++ ) {
			color[c] *= color[3];
		}
	}
	if ( qs.darkenByAlpha ) {
		const float a = idMath::ClampFloat( 0.0f, 1.0f, color[3] );
		color[0] = color[1] = color[2] = a;
		color[3] = 1.0f;
	}
}

// a name kept with the others of the frame; its offset in quadText
static int QuadText( const char *text ) {
	const int at = quadText.Num();
	const int len = (int)strlen( text ) + 1;
	quadText.SetNum( at + len, false );
	memcpy( quadText.Ptr() + at, text, len );
	return at;
}

// a quad, its corners already in the order of d3e_quad_t - or in any order
// round it, with st (D3E_QUADF_ST) their texture coordinates; false when the
// list is full
static bool AddQuad( const idVec3 corner[4], const float color[4], const idStr &image, int blend, int kind,
					 const char *system, int flags = 0, const float st[4][2] = NULL,
					 const quadStage_t *haze = NULL, float depthHack = 0.0f ) {
	if ( sceneQuads.Num() >= D3E_MAX_QUADS ) {
		return false;
	}
	// nothing to draw: black added or darkening, a blend at alpha 0 (a heat
	// haze has no colour of its own)
	const float brightest = Max( color[0], Max( color[1], color[2] ) );
	if ( blend != D3E_QUAD_HAZE && ( blend == D3E_QUAD_BLEND ? color[3] : brightest ) <= 1.0f / 255.0f ) {
		return true;
	}
	d3e_quad_t &q = sceneQuads.Alloc();
	memset( &q, 0, sizeof( q ) );
	for ( int i = 0; i < 4; i++ ) {
		for ( int k = 0; k < 3; k++ ) {
			q.corner[i][k] = corner[i][k];
		}
	}
	for ( int c = 0; c < 4; c++ ) {
		q.color[c] = idMath::ClampFloat( 0.0f, 1.0f, color[c] );
	}
	q.blend = blend;
	q.kind = kind;
	q.flags = flags;
	if ( st ) {
		q.flags |= D3E_QUADF_ST;
		memcpy( q.st, st, sizeof( q.st ) );
	} else {
		q.flags &= ~D3E_QUADF_ST;
	}
	// the image's name and its system's, kept with the others of the frame
	quadTextOffsets.Append( QuadText( image.c_str() ) );
	quadSystemOffsets.Append( QuadText( system ? system : "" ) );
	// version 20: a heat haze's mask and scroll and magnitude
	const bool isHaze = blend == D3E_QUAD_HAZE && haze;
	quadMaskOffsets.Append( QuadText( isHaze ? haze->mask.c_str() : "" ) );
	for ( int c = 0; c < 4; c++ ) {
		q.haze[c] = isHaze ? haze->haze[c] : 0.0f;
	}
	q.depth_hack = depthHack;
	return true;
}

static bool IsParticleModel( const idRenderModel *model ) {
	if ( !model ) {
		return false;
	}
	const char *name = model->Name();
	const char *ext = strrchr( name, '.' );
	return ( ext && !idStr::Icmp( ext, ".prt" ) ) || !idStr::Icmp( name, "_SmokeParticle_Snapshot_" );
}

/*
A PARTICLE'S DEPTH HACK (version 21, d3e_quad_t.depth_hack). Matt,
2026-12-01: "On Doom3 when you shoot a monster there should be a blood
particle/sprite effect where your shot lands." A shot's blood is the damage
def's smoke_wound_flesh (burstysquirt.prt: bloodspray1/4, "blend blend")
thrown from where the shot met the body's collision model (its articulated
figure's boxes, not the mesh drawn: the spray can start under the skin, and
half of it flies inward), and its decl asks for it to be drawn 20 units
nearer the view (depthHack 20). Doom 3 did that for a .prt model's particles only; the
blood comes out of the game's smoke system (one model, "_SmokeParticle_
Snapshot_", a surface a stage, naming neither), so its decl is found by the
material: among the parsed decls the game throws through the smoke system
(those an entity def names with a smoke_* key: smoke_wound_flesh, smoke_fly,
smoke_muzzle...) with a stage of it, the least depthHack - a picture two of
them share is pulled only as far as both ask. By the stock defs only the
blood decls ask (bloodwound, burstysquirt, chainsawwound, gibwound 20; a
trite's burn_trite 10) and debristrail (8), which shares barrelpoof with the
muzzle smoke and rocket trails (0): a muzzle's smoke stays where it was. A
material's is kept until the next map.
*/
static idList<const idMaterial *>	smokeHackMaterials;
static idList<float>				smokeHackValues;

static void ForgetSmokeDepthHacks( void ) {
	smokeHackMaterials.Clear();
	smokeHackValues.Clear();
}

static float SmokeDepthHack( const idMaterial *material ) {
	const int at = smokeHackMaterials.FindIndex( material );
	if ( at >= 0 ) {
		return smokeHackValues[at];
	}
	// the smoke system's decls: the game found each by a def's smoke_* key, so
	// that def is parsed ("burn_imp.prt-body2": the decl, then a joint)
	idStrList smokeDecls;
	const int numDefs = declManager->GetNumDecls( DECL_ENTITYDEF );
	for ( int i = 0; i < numDefs; i++ ) {
		const idDecl *decl = declManager->DeclByIndex( DECL_ENTITYDEF, i, false );
		if ( !decl || decl->GetState() != DS_PARSED ) {
			continue;
		}
		const idDict &dict = static_cast<const idDeclEntityDef *>( decl )->dict;
		for ( const idKeyValue *kv = dict.MatchPrefix( "smoke_" ); kv; kv = dict.MatchPrefix( "smoke_", kv ) ) {
			idStr name = kv->GetValue();
			const int dot = name.Find( '.' );
			if ( dot >= 0 ) {
				name.CapLength( dot );
			}
			name.ToLower();
			if ( name.Length() && smokeDecls.FindIndex( name ) < 0 ) {
				smokeDecls.Append( name );
			}
		}
	}
	// a material is drawn only once its decl is parsed (EmitSmoke has it)
	float hack = 0.0f;
	bool found = false;
	const int num = declManager->GetNumDecls( DECL_PARTICLE );
	for ( int i = 0; i < num; i++ ) {
		const idDecl *decl = declManager->DeclByIndex( DECL_PARTICLE, i, false );
		if ( !decl || decl->GetState() != DS_PARSED ) {
			continue;
		}
		const idDeclParticle *system = static_cast<const idDeclParticle *>( decl );
		bool uses = false;
		for ( int s = 0; s < system->stages.Num() && !uses; s++ ) {
			uses = system->stages[s] && system->stages[s]->material == material;
		}
		if ( !uses ) {
			continue;
		}
		idStr name = system->GetName();
		name.ToLower();
		if ( smokeDecls.FindIndex( name ) < 0 ) {
			continue;
		}
		hack = found ? Min( hack, system->depthHack ) : system->depthHack;
		found = true;
	}
	hack = Max( hack, 0.0f );
	smokeHackMaterials.Append( material );
	smokeHackValues.Append( hack );
	return hack;
}

/*
A MODEL'S OWN PARTICLES (version 17). Matt, 2026-11-29, of mc_underground's
hell invasion: "The flying skull should look like it's on fire." Its fire is
not a particle model: chestskull.md5mesh's "bugger" triangle is drawn with
"deform particle2 ghostskull", and the front end turns it into the system's
particles as it adds the surface (tr_deform.cpp R_ParticleDeform): a draw
surface for each stage - the stage's own material (boomboom2's added
fireballs, fbeam), its vertices in frame memory - in the skull's space. Those
are taken here as the particle models' are, named by the system.
*/
struct particleDeform_t {
	const viewEntity_t		*space;
	const idDeclParticle	*system;
};

// the system a draw surface is a particle of, made by a deform of its entity's
// model; NULL when it is not
static const idDeclParticle *DeformParticleSystem( const drawSurf_t *ds, const particleDeform_t *deforms, int numDeforms ) {
	if ( ds->material->Deform() != DFRM_NONE ) {
		return NULL;
	}
	for ( int d = 0; d < numDeforms; d++ ) {
		if ( deforms[d].space != ds->space ) {
			continue;
		}
		const idDeclParticle *system = deforms[d].system;
		for ( int s = 0; s < system->stages.Num(); s++ ) {
			if ( system->stages[s] && system->stages[s]->material == ds->material ) {
				return system;
			}
		}
	}
	return NULL;
}

// the report below, which was always on: 72 lines of "particle surface ... /
// particle deform(s) (ghostskull)" in the console (Matt, 2026-12-01, "get rid
// of this console spam"). Kept for the next time particles go missing.
static idCVar d3e_particleLog( "d3e_particleLog", "0", CVAR_RENDERER | CVAR_BOOL,
	"print which surfaces the particle deforms make (first 3 frames, then 1 in 30, 24 at most)" );

// one particle surface's vertices - four a particle, in its model's space
// (modelMatrix) - as quads of its stage (qs); false when the list is full
static bool ParticleQuads( const idDrawVert *verts, int numVerts, const float modelMatrix[16], const quadStage_t &qs,
						   const char *system, float depthHack ) {
	// four vertices a particle (idRenderModelPrt: indexes i, i+2, i+3, i, i+3, i+1)
	for ( int v = 0; v + 3 < numVerts; v += 4 ) {
		const idDrawVert *dv = verts + v;
		// the corners by their s and t, high or low within the quad's own
		float smin = dv[0].st[0], smax = smin, tmin = dv[0].st[1], tmax = tmin;
		for ( int k = 1; k < 4; k++ ) {
			smin = Min( smin, dv[k].st[0] );
			smax = Max( smax, dv[k].st[0] );
			tmin = Min( tmin, dv[k].st[1] );
			tmax = Max( tmax, dv[k].st[1] );
		}
		int slot[4] = { -1, -1, -1, -1 };	// d3e_quad_t's corner -> vertex
		bool ok = smax > smin && tmax > tmin;
		for ( int k = 0; k < 4 && ok; k++ ) {
			const int hiS = dv[k].st[0] > ( smin + smax ) * 0.5f;
			const int hiT = dv[k].st[1] > ( tmin + tmax ) * 0.5f;
			// (0, 1) (0, 0) (1, 0) (1, 1)
			const int c = hiS ? ( hiT ? 3 : 2 ) : ( hiT ? 0 : 1 );
			if ( slot[c] >= 0 ) {
				ok = false;
			}
			slot[c] = k;
		}
		if ( !ok ) {
			// ParticleVerts' own order: (s0, t0) (s1, t0) (s0, t1) (s1, t1)
			slot[0] = 2; slot[1] = 0; slot[2] = 1; slot[3] = 3;
		}
		idVec3 corner[4];
		float raw[4][2], st[4][2];
		for ( int k = 0; k < 4; k++ ) {
			R_LocalPointToGlobal( modelMatrix, dv[slot[k]].xyz, corner[k] );
			raw[k][0] = dv[slot[k]].st[0];
			raw[k][1] = dv[slot[k]].st[1];
		}
		// version 14: its corners' own (s, t) - one frame of an animated
		// particle's strip (animationFrames), not the whole strip
		QuadStageST( qs, raw, st );
		float vc[4], color[4];
		for ( int c = 0; c < 4; c++ ) {
			vc[c] = dv[0].color[c] * ( 1.0f / 255.0f );
		}
		QuadStageColor( qs, vc, color );
		if ( !AddQuad( corner, color, qs.image, qs.blend, D3E_QUAD_PARTICLE, system,
					   qs.clamp ? D3E_QUADF_CLAMP : 0, st, &qs, depthHack ) ) {
			return false;
		}
	}
	return true;
}

// the render entities whose particles the view made (CaptureParticles), by
// index: the rest within reach are made here (PARTICLES OUT OF VIEW)
static idList<byte>			particlesByIndex;

// the particles of the view's particle systems (EFFECTS)
static void CaptureParticles( const viewDef_t *viewDef ) {
	particlesByIndex.SetNum( viewDef->renderWorld ? viewDef->renderWorld->entityDefs.Num() : 0, false );
	if ( particlesByIndex.Num() ) {
		memset( particlesByIndex.Ptr(), 0, particlesByIndex.Num() );
	}
	// the surfaces deformed into particles, and by which systems
	particleDeform_t deforms[64];
	int numDeforms = 0;
	for ( int i = 0; i < viewDef->numDrawSurfs && numDeforms < 64; i++ ) {
		const drawSurf_t *ds = viewDef->drawSurfs[i];
		if ( !ds || !ds->material || !ds->space ) {
			continue;
		}
		const deform_t deform = ds->material->Deform();
		if ( deform != DFRM_PARTICLE && deform != DFRM_PARTICLE2 ) {
			continue;
		}
		const idDeclParticle *system = static_cast<const idDeclParticle *>( ds->material->GetDeformDecl() );
		if ( !system ) {
			continue;
		}
		deforms[numDeforms].space = ds->space;
		deforms[numDeforms].system = system;
		numDeforms++;
	}
	// once: what a model's particles came to (and, none matched, what else is
	// in its space)
	static int deformsReported, deformFrames;
	// the first three frames, then one in 30 for a while
	if ( numDeforms && d3e_particleLog.GetBool()
		 && ( deformsReported < 3 || ( ++deformFrames % 30 == 0 && deformsReported < 24 ) ) ) {
		int matched = 0;
		for ( int i = 0; i < viewDef->numDrawSurfs; i++ ) {
			const drawSurf_t *ds = viewDef->drawSurfs[i];
			if ( ds && ds->material && ds->space && DeformParticleSystem( ds, deforms, numDeforms ) ) {
				matched++;
				// what the capture below makes of it
				int found = 0;
				quadStage_t qs;
				for ( int st = 0; ds->shaderRegisters && st < ds->material->GetNumStages() && !found; st++ ) {
					found = QuadStageAt( ds->material, ds->shaderRegisters, st, qs );
				}
				common->Printf( "Q2RTX:   particle surface %s: %d verts%s, entity %s, stage %d\n", ds->material->GetName(),
								ds->geo ? ds->geo->numVerts : -1, ds->geo && ds->geo->verts ? "" : " (none on the CPU)",
								ds->space->entityDef ? "yes" : "NO", found );
			}
		}
		common->Printf( "Q2RTX: %d particle deform(s) (%s), %d particle surfaces made of them\n", numDeforms,
						deforms[0].system->GetName(), matched );
		if ( !matched ) {
			for ( int i = 0; i < viewDef->numDrawSurfs; i++ ) {
				const drawSurf_t *ds = viewDef->drawSurfs[i];
				if ( ds && ds->material && ds->space == deforms[0].space ) {
					common->Printf( "Q2RTX:   in its space: %s (deform %d, %d verts%s)\n", ds->material->GetName(),
									(int)ds->material->Deform(), ds->geo ? ds->geo->numVerts : -1,
									ds->geo && ds->geo->verts ? "" : ", none on the CPU" );
				}
			}
		}
		deformsReported++;
	}

	for ( int i = 0; i < viewDef->numDrawSurfs; i++ ) {
		const drawSurf_t *ds = viewDef->drawSurfs[i];
		if ( !ds || !ds->geo || !ds->material || !ds->space || !ds->shaderRegisters ) {
			continue;
		}
		const idRenderEntityLocal *def = ds->space->entityDef;
		if ( !def ) {
			continue;
		}
		const idDeclParticle *deformSystem = NULL;
		if ( !IsParticleModel( def->parms.hModel ) ) {
			deformSystem = numDeforms ? DeformParticleSystem( ds, deforms, numDeforms ) : NULL;
			if ( !deformSystem ) {
				continue;
			}
		}
		// the view made this entity's particles (PARTICLES OUT OF VIEW)
		if ( def->index >= 0 && def->index < particlesByIndex.Num() ) {
			particlesByIndex[def->index] = 1;
		}
		const srfTriangles_t *tri = ds->geo;
		if ( !tri->verts || tri->numVerts < 4 ) {
			continue;
		}
		// its first stage drawn now
		quadStage_t qs;
		int found = 0;
		for ( int s = 0; s < ds->material->GetNumStages() && !found; s++ ) {
			found = QuadStageAt( ds->material, ds->shaderRegisters, s, qs );
		}
		if ( found <= 0 ) {
			quadsSkipped += found < 0;
			continue;
		}
		// its particle decl: the .prt model's name without the extension; the
		// smoke system's snapshot has none of its own
		idStr system = deformSystem ? deformSystem->GetName() : def->parms.hModel->Name();
		float depthHack;		// version 21: its decl's (A PARTICLE'S DEPTH HACK)
		if ( deformSystem ) {
			// a model's own: named by its system already; drawn where it is,
			// as Doom 3 drew it (R_ParticleDeform has no depth hack)
			depthHack = 0.0f;
		} else if ( !idStr::Icmp( system, "_SmokeParticle_Snapshot_" ) ) {
			system = "";
			depthHack = SmokeDepthHack( ds->material );
		} else {
			system.StripFileExtension();
			depthHack = def->parms.hModel->DepthHack();
		}
		if ( !ParticleQuads( tri->verts, tri->numVerts, ds->space->modelMatrix, qs, system.c_str(), depthHack ) ) {
			return;
		}
	}
}

/*
PARTICLES OUT OF VIEW. Matt, 2026-12-10, commoutside's burning rubble (its
commo_hellgoo2.lwo's "deform particle hell_lavasparks" surface): "it stops
drawing when I look away and makes the light disapear. I so a couple other
things doing that. Can we make sure that doesn't happen?" The front end makes
a particle system's particles only for a view that draws it - a .prt model's
snapshot (R_EntityDefDynamicModel), a model's "deform particle" surface
(R_ParticleDeform) - and the view's frustum has culled every one behind you,
so the light the host makes of them (an effect's is_light, a spark's) went
with them. Here every particle model, and every static model's deform
particle surface, the view did not make (particlesByIndex) and that is within
d3e_particleReach units of the view by the way through the portals (THE WAY
TO THE VIEW: not behind a closed door) is made as the front end would make
it - the snapshot into a cache of this file's own, the deform with
R_ParticleDeform's own steps - after the view's own, so they never take its
room in the list. A model that is animated (a monster's md5) is left as it
was: its pose is the front end's. 0 = the view's only, as before.
*/
static idCVar d3e_particleReach( "d3e_particleReach", "2048", CVAR_RENDERER | CVAR_FLOAT,
	"particles out of view are made within this many units of the view (through the portals); 0 = only the view's" );

static float EntityRoute( const idRenderWorldLocal *world, const idRenderEntityLocal *def, const idVec3 &origin,
						  const idVec3 &view );

/* a .prt model's snapshots for the entities out of view, by entity index - and
   whose each one is: the entity and model it was made for, in the world it was
   made in. Doom 3 gives a freed entity's index to the next one made, and a
   snapshot handed back to InstantiateDynamicModel (its cachedModel) is filled
   in place - each stage's surface keeps the vertices it was first given room
   for. A snapshot made for one system and handed to another with more
   particles a stage was written past its end, in the engine's idDrawVert
   block allocator (Matt, 2026-12-11, commoutside: the gibs' blood and smoke
   systems took freed indices; idDynamicBlockAlloc<idDrawVert>::FreeInternal
   read a block header that was a vertex's 1.0f, 0x3f800018 - access
   violation on the game's thread, and the crash filter's VID_Shutdown there
   hung the game with its window gone). One whose entity, model or world is not
   this one's is deleted, and a new one made. */
typedef struct {
	idRenderModel					*snap;
	const idRenderEntityLocal		*def;
	const idRenderModel				*model;
} outOfViewSnapshot_t;
static idList<outOfViewSnapshot_t>	outOfViewSnapshots;
static const idRenderWorldLocal		*outOfViewWorld;
static idList<idDrawVert>		outOfViewVerts;

static void FreeOutOfViewSnapshots( void ) {
	for ( int k = 0; k < outOfViewSnapshots.Num(); k++ ) {
		delete outOfViewSnapshots[k].snap;
	}
	outOfViewSnapshots.Clear();
}

// whether a static model has a surface drawn with "deform particle"
static bool HasParticleDeform( const idRenderModel *model, const renderEntity_t &parms ) {
	for ( int i = 0; i < model->NumSurfaces(); i++ ) {
		const modelSurface_t *surf = model->Surface( i );
		const idMaterial *shader = surf ? R_RemapShaderBySkin( surf->shader, parms.customSkin, parms.customShader ) : NULL;
		if ( shader && ( shader->Deform() == DFRM_PARTICLE || shader->Deform() == DFRM_PARTICLE2 ) ) {
			return true;
		}
	}
	return false;
}

// a particle stage's material at the entity's parms now: its first stage drawn
static int ParticleStageAt( const idMaterial *material, const viewDef_t *viewDef, const renderEntity_t &parms,
							quadStage_t &qs ) {
	quadRegisters.SetNum( Max( material->GetNumRegisters(), 1 ), false );
	float *regs = quadRegisters.Ptr();
	material->EvaluateRegisters( regs, parms.shaderParms, viewDef, parms.referenceSound );
	int found = 0;
	for ( int s = 0; s < material->GetNumStages() && !found; s++ ) {
		found = QuadStageAt( material, regs, s, qs );
	}
	return found;
}

// a surface's "deform particle": its system's particles over its triangles, as
// R_ParticleDeform makes them (useArea: DFRM_PARTICLE); false when the list is full
static bool OutOfViewDeform( const idRenderEntityLocal *def, const srfTriangles_t *srcTri,
							 const idDeclParticle *system, bool useArea, const viewDef_t *viewDef ) {
	const renderEntity_t &parms = def->parms;
	const int numSourceTris = srcTri->numIndexes / 3;
	if ( numSourceTris <= 0 || !srcTri->verts || !srcTri->indexes ) {
		return true;
	}
	idList<float> areas;
	float totalArea = 0.0f;
	if ( useArea ) {
		areas.SetNum( numSourceTris );
		for ( int t = 0; t < numSourceTris; t++ ) {
			areas[t] = totalArea;
			totalArea += idWinding::TriangleArea( srcTri->verts[srcTri->indexes[t * 3 + 0]].xyz,
												  srcTri->verts[srcTri->indexes[t * 3 + 1]].xyz,
												  srcTri->verts[srcTri->indexes[t * 3 + 2]].xyz );
		}
	}
	particleGen_t g;
	g.renderEnt = &parms;
	g.renderView = &viewDef->renderView;
	g.origin.Zero();
	g.axis = mat3_identity;
	for ( int currentTri = 0; currentTri < ( useArea ? 1 : numSourceTris ); currentTri++ ) {
		for ( int stageNum = 0; stageNum < system->stages.Num(); stageNum++ ) {
			const idParticleStage *stage = system->stages[stageNum];
			if ( !stage || !stage->material || !stage->cycleMsec || stage->hidden ) {
				continue;
			}
			quadStage_t qs;
			if ( ParticleStageAt( stage->material, viewDef, parms, qs ) <= 0 ) {
				continue;
			}
			const int totalParticles = useArea ? (int)( stage->totalParticles * totalArea / 4096.0 ) : stage->totalParticles;
			if ( totalParticles <= 0 ) {
				continue;
			}
			outOfViewVerts.SetNum( 4 * totalParticles * stage->NumQuadsPerParticle(), false );
			int numVerts = 0;
			idRandom steppingRandom, steppingRandom2;
			const int stageAge = g.renderView->time + parms.shaderParms[SHADERPARM_TIMEOFFSET] * 1000 - stage->timeOffset * 1000;
			const int stageCycle = stageAge / stage->cycleMsec;
			steppingRandom.SetSeed( ( ( stageCycle << 10 ) & idRandom::MAX_RAND ) ^
									(int)( parms.shaderParms[SHADERPARM_DIVERSITY] * idRandom::MAX_RAND ) );
			steppingRandom2.SetSeed( ( ( ( stageCycle - 1 ) << 10 ) & idRandom::MAX_RAND ) ^
									 (int)( parms.shaderParms[SHADERPARM_DIVERSITY] * idRandom::MAX_RAND ) );
			for ( int index = 0; index < totalParticles; index++ ) {
				g.index = index;
				steppingRandom.RandomInt();
				steppingRandom2.RandomInt();
				const int bunchOffset = stage->particleLife * 1000 * stage->spawnBunching * index / totalParticles;
				const int particleAge = stageAge - bunchOffset;
				const int particleCycle = particleAge / stage->cycleMsec;
				if ( particleCycle < 0 || ( stage->cycles && particleCycle >= stage->cycles ) ) {
					continue;
				}
				g.random = particleCycle == stageCycle ? steppingRandom : steppingRandom2;
				const int inCycleTime = particleAge - particleCycle * stage->cycleMsec;
				if ( parms.shaderParms[SHADERPARM_PARTICLE_STOPTIME] &&
					 g.renderView->time - inCycleTime >= parms.shaderParms[SHADERPARM_PARTICLE_STOPTIME] * 1000 ) {
					continue;
				}
				g.frac = (float)inCycleTime / ( stage->particleLife * 1000 );
				if ( g.frac < 0 || g.frac > 1.0 ) {
					continue;
				}
				int pointTri = currentTri;
				if ( useArea ) {
					pointTri = idBinSearch_LessEqual<float>( areas.Ptr(), numSourceTris, g.random.RandomFloat() * totalArea );
				}
				const idDrawVert *v1 = &srcTri->verts[srcTri->indexes[pointTri * 3 + 0]];
				const idDrawVert *v2 = &srcTri->verts[srcTri->indexes[pointTri * 3 + 1]];
				const idDrawVert *v3 = &srcTri->verts[srcTri->indexes[pointTri * 3 + 2]];
				float f1 = g.random.RandomFloat();
				float f2 = g.random.RandomFloat();
				float f3 = g.random.RandomFloat();
				const float ft = 1.0f / ( f1 + f2 + f3 + 0.0001f );
				f1 *= ft;
				f2 *= ft;
				f3 *= ft;
				g.origin = v1->xyz * f1 + v2->xyz * f2 + v3->xyz * f3;
				g.axis[0] = v1->tangents[0] * f1 + v2->tangents[0] * f2 + v3->tangents[0] * f3;
				g.axis[1] = v1->tangents[1] * f1 + v2->tangents[1] * f2 + v3->tangents[1] * f3;
				g.axis[2] = v1->normal * f1 + v2->normal * f2 + v3->normal * f3;
				g.originalRandom = g.random;
				g.age = g.frac * stage->particleLife;
				numVerts += stage->CreateParticle( &g, outOfViewVerts.Ptr() + numVerts );
			}
			// a model's own: named by its system, drawn where it is (no depth hack)
			if ( !ParticleQuads( outOfViewVerts.Ptr(), numVerts, def->modelMatrix, qs, system->GetName(), 0.0f ) ) {
				return false;
			}
		}
	}
	return true;
}

static void CaptureParticlesOutOfView( const viewDef_t *viewDef ) {
	const float reach = d3e_particleReach.GetFloat();
	const idRenderWorldLocal *world = viewDef->renderWorld;
	if ( reach <= 0.0f || !world || r_skipParticles.GetBool() ) {
		return;
	}
	const renderView_t &rv = viewDef->renderView;
	// another world (a map change): its snapshots are none of this one's
	if ( world != outOfViewWorld ) {
		FreeOutOfViewSnapshots();
		outOfViewWorld = world;
	}
	for ( int i = 0; i < world->entityDefs.Num(); i++ ) {
		idRenderEntityLocal *def = world->entityDefs[i];
		if ( !def || !def->parms.hModel || def->index < 0 ) {
			continue;
		}
		if ( def->index < particlesByIndex.Num() && particlesByIndex[def->index] ) {
			continue;	// the view made them
		}
		const renderEntity_t &parms = def->parms;
		idRenderModel *model = parms.hModel;
		if ( model->IsDefaultModel() || model->IsStaticWorldModel() ) {
			continue;
		}
		// drawn only in some other view, or not in this one
		if ( ( parms.allowSurfaceInViewID && parms.allowSurfaceInViewID != rv.viewID ) ||
			 ( parms.suppressSurfaceInViewID && parms.suppressSurfaceInViewID == rv.viewID ) ) {
			continue;
		}
		const bool prt = IsParticleModel( model ) && idStr::Icmp( model->Name(), "_SmokeParticle_Snapshot_" );
		if ( !prt && ( model->IsDynamicModel() != DM_STATIC || !HasParticleDeform( model, parms ) ) ) {
			continue;
		}
		const float route = EntityRoute( world, def, parms.origin, rv.vieworg );
		if ( route < 0.0f || route > reach ) {
			continue;
		}

		if ( !prt ) {
			for ( int s = 0; s < model->NumSurfaces(); s++ ) {
				const modelSurface_t *surf = model->Surface( s );
				const idMaterial *shader = surf ? R_RemapShaderBySkin( surf->shader, parms.customSkin, parms.customShader ) : NULL;
				if ( !shader || !surf->geometry ||
					 ( shader->Deform() != DFRM_PARTICLE && shader->Deform() != DFRM_PARTICLE2 ) ) {
					continue;
				}
				const idDeclParticle *system = static_cast<const idDeclParticle *>( shader->GetDeformDecl() );
				if ( system && !OutOfViewDeform( def, surf->geometry, system, shader->Deform() == DFRM_PARTICLE, viewDef ) ) {
					return;
				}
			}
			continue;
		}

		// a .prt model: its snapshot now, as the front end makes one
		if ( def->index >= outOfViewSnapshots.Num() ) {
			const int was = outOfViewSnapshots.Num();
			outOfViewSnapshots.SetNum( def->index + 1 );
			for ( int k = was; k < outOfViewSnapshots.Num(); k++ ) {
				memset( &outOfViewSnapshots[k], 0, sizeof( outOfViewSnapshots[k] ) );
			}
		}
		outOfViewSnapshot_t &cache = outOfViewSnapshots[def->index];
		// made for another entity or system at this index: not filled in place
		if ( cache.snap && ( cache.def != def || cache.model != model ) ) {
			delete cache.snap;
			cache.snap = NULL;
		}
		idRenderModel *snap = model->InstantiateDynamicModel( &parms, viewDef, cache.snap );
		cache.snap = snap;
		cache.def = def;
		cache.model = model;
		if ( !snap ) {
			continue;
		}
		idStr name = model->Name();
		name.StripFileExtension();
		for ( int s = 0; s < snap->NumSurfaces(); s++ ) {
			const modelSurface_t *surf = snap->Surface( s );
			const srfTriangles_t *tri = surf ? surf->geometry : NULL;
			const idMaterial *shader = surf ? R_RemapShaderBySkin( surf->shader, parms.customSkin, parms.customShader ) : NULL;
			if ( !tri || !tri->verts || tri->numVerts < 4 || !shader ) {
				continue;
			}
			quadStage_t qs;
			if ( ParticleStageAt( shader, viewDef, parms, qs ) <= 0 ) {
				continue;
			}
			if ( !ParticleQuads( tri->verts, tri->numVerts, def->modelMatrix, qs, name.c_str(), model->DepthHack() ) ) {
				return;
			}
		}
	}
}

// the decals of the view's world, at the view's time (EFFECTS)
static void CaptureDecals( const viewDef_t *viewDef ) {
	const idRenderWorldLocal *world = viewDef->renderWorld;
	const int now = viewDef->renderView.time;
	float parms[MAX_ENTITY_SHADER_PARMS];
	for ( int k = 0; k < MAX_ENTITY_SHADER_PARMS; k++ ) {
		parms[k] = k < 4 ? 1.0f : 0.0f;
	}
	// the newest last: over the older where they overlap
	for ( int n = 0; n < D3E_MAX_DECALS; n++ ) {
		d3eDecal_t &d = decals[( decalNext + n ) % D3E_MAX_DECALS];
		if ( !d.world || d.world != world ) {
			continue;
		}
		const decalInfo_t info = d.material->GetDecalInfo();
		const int age = Max( 0, now - d.startTime );
		if ( age > info.stayTime + info.fadeTime ) {
			d.world = NULL;		// over
			continue;
		}
		const float f = age <= info.stayTime ? 0.0f : (float)( age - info.stayTime ) / Max( info.fadeTime, 1 );

		quadRegisters.SetNum( Max( d.material->GetNumRegisters(), 1 ), false );
		float *regs = quadRegisters.Ptr();
		d.material->EvaluateRegisters( regs, parms, viewDef, NULL );
		// the fade is the decal's vertex colour (ModelDecal.cpp AddDecalDrawSurf)
		float vc[4];
		for ( int c = 0; c < 4; c++ ) {
			vc[c] = idMath::ClampFloat( 0.0f, 1.0f, info.start[c] + ( info.end[c] - info.start[c] ) * f );
		}
		// the winding's (1, 1) (0, 1) (0, 0) (1, 0) as (0, 1) (0, 0) (1, 0) (1, 1)
		idVec3 corner[4] = { d.corner[1], d.corner[2], d.corner[3], d.corner[0] };
		static const float raw[4][2] = { { 0, 1 }, { 0, 0 }, { 1, 0 }, { 1, 1 } };
		// every stage that is on, each a quad (version 14): a scorch's dark mark
		// and the glow over it - the glow a little in front (D3E_DECAL_STAGE_LIFT)
		for ( int s = 0; s < d.material->GetNumStages(); s++ ) {
			quadStage_t qs;
			const int r = QuadStageAt( d.material, regs, s, qs );
			if ( r <= 0 || qs.blend == D3E_QUAD_HAZE ) {
				quadsSkipped += r < 0;
				continue;
			}
			float color[4], st[4][2];
			QuadStageColor( qs, vc, color );
			QuadStageST( qs, raw, st );
			if ( !AddQuad( corner, color, qs.image, qs.blend, D3E_QUAD_DECAL, "", qs.clamp ? D3E_QUADF_CLAMP : 0,
						   qs.hasMatrix ? st : NULL ) ) {
				return;
			}
			for ( int k = 0; k < 4; k++ ) {
				corner[k] += d.out * D3E_DECAL_STAGE_LIFT;
			}
		}
	}
}

/*
THE DEFORMED SURFACES (version 14). Matt, 2026-11-28, firing the plasma gun:
"there are no plasma projectiles and it's supposed to leave scorch marks and
just everything about the firing of this gun is wrong", "the plasma gun should
have a gas effect coming out of the blue parts while firing", and of the
machine gun "the muzzle flash is missing".

They are all "deform sprite" or "deform tube" surfaces, which the host's own
models cannot draw (its materials leave them out): a gun's muzzle flash (on
the view weapon, shown by its stage's condition for a moment after each shot
- parm4, idWeapon's flash time), a plasma bolt (plasma_bolt.lwo: two added,
rotating sprites), the plasma gun's canister flames (p1x/p2x/p3x: tubes at
rgb parm6, idWeapon::UpdateNozzleFx's fade after a shot). The front end has
turned them to face this view (tr_light.cpp R_AddDrawSurf -> R_DeformDrawSurf)
with the entity's registers evaluated: taken here like the particles, every
quad of every stage that is on, with its stage's texture coordinates (one
frame of a flash's strip, scrolled and turned as the stage says), and on the
view weapon flagged so, for the host to draw where it draws the gun.
*/
static void CaptureDeforms( const viewDef_t *viewDef ) {
	for ( int i = 0; i < viewDef->numDrawSurfs; i++ ) {
		const drawSurf_t *ds = viewDef->drawSurfs[i];
		if ( !ds || !ds->geo || !ds->material || !ds->space || !ds->shaderRegisters ) {
			continue;
		}
		const deform_t deform = ds->material->Deform();
		if ( deform != DFRM_SPRITE && deform != DFRM_TUBE ) {
			continue;
		}
		const srfTriangles_t *tri = ds->geo;
		if ( !tri->indexes || tri->numIndexes < 6 || tri->numVerts <= 0 ) {
			continue;
		}
		// turned, its vertices are only in the vertex cache's frame memory
		// (R_FinishDeform), which the null GL keeps (D3E_NullGLStream); not
		// turned (no room in the cache), they are the surface's own
		const idDrawVert *verts = tri->verts;
		const vertCache_t *cache = tri->ambientCache;
		if ( !verts && cache && !cache->indexBuffer ) {
			const size_t need = (size_t)cache->offset + (size_t)tri->numVerts * sizeof( idDrawVert );
			if ( cache->vbo ) {
				size_t size;
				const byte *base = D3E_NullGLStream( cache->vbo, &size );
				if ( base && cache->offset >= 0 && need <= size ) {
					verts = (const idDrawVert *)( base + cache->offset );
				}
			} else if ( cache->virtMem && cache->offset >= 0 ) {
				verts = (const idDrawVert *)( (const byte *)cache->virtMem + cache->offset );
			}
		}
		if ( !verts ) {
			if ( deformsLost++ == 0 ) {
				common->Printf( "Q2RTX: a deformed surface (%s) with no vertices to take - not drawn\n",
								ds->material->GetName() );
			}
			continue;
		}
		const int flags = ds->space->weaponDepthHack ? D3E_QUADF_WEAPON : 0;
		for ( int s = 0; s < ds->material->GetNumStages(); s++ ) {
			quadStage_t qs;
			const int r = QuadStageAt( ds->material, ds->shaderRegisters, s, qs );
			if ( r <= 0 ) {
				quadsSkipped += r < 0;
				continue;
			}
			// a quad is two triangles: the two corners both have (a diagonal),
			// and one of each's own - round it as own, shared, own, shared
			for ( int q = 0; q + 5 < tri->numIndexes; q += 6 ) {
				const glIndex_t *ix = tri->indexes + q;
				int shared[2], numShared = 0, own[2] = { -1, -1 };
				for ( int k = 0; k < 3; k++ ) {
					if ( ix[k] == ix[3] || ix[k] == ix[4] || ix[k] == ix[5] ) {
						if ( numShared < 2 ) {
							shared[numShared] = ix[k];
						}
						numShared++;
					} else {
						own[0] = ix[k];
					}
					if ( ix[3 + k] != ix[0] && ix[3 + k] != ix[1] && ix[3 + k] != ix[2] ) {
						own[1] = ix[3 + k];
					}
				}
				if ( numShared != 2 || own[0] < 0 || own[1] < 0 ) {
					continue;
				}
				const int vert[4] = { own[0], shared[0], own[1], shared[1] };
				idVec3 corner[4];
				float raw[4][2], st[4][2];
				bool ok = true;
				for ( int k = 0; k < 4; k++ ) {
					if ( vert[k] >= tri->numVerts ) {
						ok = false;
						break;
					}
					const idDrawVert &dv = verts[vert[k]];
					R_LocalPointToGlobal( ds->space->modelMatrix, dv.xyz, corner[k] );
					raw[k][0] = dv.st[0];
					raw[k][1] = dv.st[1];
				}
				if ( !ok ) {
					continue;
				}
				QuadStageST( qs, raw, st );
				// R_AutospriteDeform leaves the vertex colour unset: white
				// unless the stage asks for it (none of these do)
				float vc[4] = { 1, 1, 1, 1 };
				if ( qs.vertexColor && deform != DFRM_SPRITE ) {
					for ( int c = 0; c < 4; c++ ) {
						vc[c] = verts[vert[0]].color[c] * ( 1.0f / 255.0f );
					}
				}
				float color[4];
				QuadStageColor( qs, vc, color );
				if ( !AddQuad( corner, color, qs.image, qs.blend, D3E_QUAD_DEFORM, "",
							   flags | ( qs.clamp ? D3E_QUADF_CLAMP : 0 ), st, &qs ) ) {
					return;
				}
			}
		}
	}
}

/*
THE HOLOGRAMS. Matt, 2026-12-21, delta1's control room: "this whole display
doesn't look right", "It probably shouldn't be emissive and just be a full
bright transparency". Its models (models/mapobjects/delta1/hologram/) are
nothing but added stages that map_delta1.script works by each entity's shader
parms: translate 0, parm3 slides a wall's picture up, centerscale parm4, parm4
opens a floor's from its middle, rgb parm5 / parm6 / parm7 fade one in. The
host's materials are one an image for every entity and read no parms, so the
pictures shrank to one texel and the layers not faded in yet were full on:
solid blocks, and lights. Here the front end has each entity's registers
evaluated, so its surfaces go to the host as the deformed ones do - every
triangle of every stage that is on, added at full bright, no light of its own.

A zeroClamp picture is nothing past its edge, where the host only repeats or
clamps: its triangles are cut to the picture.
*/
#define D3E_HOLOGRAM_PATH	"models/mapobjects/delta1/hologram/"

struct holoVert_t {
	idVec3		xyz;
	float		st[2];
};

// the part of a polygon where st[axis] is at least 0 (side 0) or at most 1
static int ClipToPicture( const holoVert_t *in, int num, int axis, int side, holoVert_t *out ) {
	int count = 0;
	for ( int i = 0; i < num; i++ ) {
		const holoVert_t &a = in[i];
		const holoVert_t &b = in[( i + 1 ) % num];
		const float da = side ? 1.0f - a.st[axis] : a.st[axis];
		const float db = side ? 1.0f - b.st[axis] : b.st[axis];
		if ( da >= 0.0f ) {
			out[count++] = a;
		}
		if ( ( da >= 0.0f ) != ( db >= 0.0f ) ) {
			const float f = da / ( da - db );
			holoVert_t &v = out[count++];
			v.xyz = a.xyz + ( b.xyz - a.xyz ) * f;
			v.st[0] = a.st[0] + ( b.st[0] - a.st[0] ) * f;
			v.st[1] = a.st[1] + ( b.st[1] - a.st[1] ) * f;
		}
	}
	return count;
}

static void CaptureHolograms( const viewDef_t *viewDef ) {
	const int pathLength = (int)strlen( D3E_HOLOGRAM_PATH );
	for ( int i = 0; i < viewDef->numDrawSurfs; i++ ) {
		const drawSurf_t *ds = viewDef->drawSurfs[i];
		if ( !ds || !ds->geo || !ds->material || !ds->space || !ds->shaderRegisters ) {
			continue;
		}
		// its sprites (the labels) are CaptureDeforms'
		const srfTriangles_t *tri = ds->geo;
		if ( ds->material->Deform() != DFRM_NONE || !tri->verts || !tri->indexes ||
			 idStr::Icmpn( ds->material->GetName(), D3E_HOLOGRAM_PATH, pathLength ) ) {
			continue;
		}
		const int sides = ds->material->GetCullType() == CT_FRONT_SIDED ? D3E_QUADF_FRONT : 0;
		for ( int s = 0; s < ds->material->GetNumStages(); s++ ) {
			quadStage_t qs;
			const int r = QuadStageAt( ds->material, ds->shaderRegisters, s, qs );
			if ( r <= 0 || qs.blend != D3E_QUAD_ADD ) {
				quadsSkipped += r != 0;
				continue;
			}
			const textureRepeat_t repeat = ds->material->GetStage( s )->texture.image->repeat;
			const bool cut = repeat == TR_CLAMP_TO_ZERO || repeat == TR_CLAMP_TO_ZERO_ALPHA;
			const float white[4] = { 1, 1, 1, 1 };
			float color[4];
			QuadStageColor( qs, white, color );
			for ( int t = 0; t + 2 < tri->numIndexes; t += 3 ) {
				float raw[4][2], st[4][2];
				holoVert_t poly[8], clipped[8];
				int num = 3;
				for ( int k = 0; k < 3; k++ ) {
					const idDrawVert &dv = tri->verts[tri->indexes[t + k]];
					R_LocalPointToGlobal( ds->space->modelMatrix, dv.xyz, poly[k].xyz );
					raw[k][0] = dv.st[0];
					raw[k][1] = dv.st[1];
				}
				raw[3][0] = raw[2][0];
				raw[3][1] = raw[2][1];
				QuadStageST( qs, raw, st );
				for ( int k = 0; k < 3; k++ ) {
					poly[k].st[0] = st[k][0];
					poly[k].st[1] = st[k][1];
				}
				for ( int edge = 0; edge < 4 && cut && num >= 3; edge++ ) {
					num = ClipToPicture( poly, num, edge >> 1, edge & 1, clipped );
					memcpy( (void *)poly, clipped, num * sizeof( poly[0] ) );
				}
				for ( int k = 2; k < num; k++ ) {
					const holoVert_t *v[4] = { &poly[0], &poly[k - 1], &poly[k], &poly[k] };
					idVec3 corner[4];
					for ( int c = 0; c < 4; c++ ) {
						corner[c] = v[c]->xyz;
						st[c][0] = v[c]->st[0];
						st[c][1] = v[c]->st[1];
					}
					if ( !AddQuad( corner, color, qs.image, D3E_QUAD_ADD, D3E_QUAD_DEFORM, "",
								   D3E_QUADF_SURFACE | sides | ( qs.clamp ? D3E_QUADF_CLAMP : 0 ), st ) ) {
						return;
					}
				}
			}
		}
	}
}

/*
DECALS AS DOOM 3 CUT THEM (version 15). The square of a projection (above,
CaptureDecals) is only where the game aimed it: a blood splat's is where a
square pushed along the shot first touched anything (Game_local.cpp
BloodSplat: a polygon traced 64 units, then ProjectDecal from its endpos) -
an edge grazing the floor stops it in mid-air, and its blood hung there as a
flat sheet across the room (Matt, 2026-11-28, #103). Doom 3 draws instead
what its renderer cut out of every surface within the projection's depth
(idRenderModelDecal: the floor's streak, round a corner, on a door that then
moves), each vertex coloured by the decal's fade over time and its depth fade.

Those triangles are in the view's draw surfaces: R_AddAmbientDrawsurfs hands
each in-view entity's decals over (idRenderModelDecal::AddDecalDrawSurf),
their vertices the decal's own, coloured for this view's time, the vertex
cache's frame-temp copy alongside. A surface whose vertices are frame-temp
and whose material the game has projected (decalMaterials, noted by
NoteDecal) is a decal: an animated model's are frame-temp too, but no model
is drawn with a decal's material. Each triangle is a quad with its last
corner doubled, at its own texture coordinates, its colour its vertices'
mean, D3E_DECAL_LIFT off its surface toward the side the view sees - and
each later stage of it D3E_DECAL_STAGE_LIFT further.

d3e_decalTris 0: the squares, as before.
*/
static idCVar d3e_decalTris( "d3e_decalTris", "1", CVAR_RENDERER | CVAR_BOOL,
	"decals as the renderer cut them onto the surfaces (1), or the squares the game projected (0)" );

static void CaptureDecalTris( const viewDef_t *viewDef ) {
	const idVec3 eye = viewDef->renderView.vieworg;
	for ( int i = 0; i < viewDef->numDrawSurfs; i++ ) {
		const drawSurf_t *ds = viewDef->drawSurfs[i];
		if ( !ds || !ds->geo || !ds->material || !ds->space || !ds->shaderRegisters ) {
			continue;
		}
		const srfTriangles_t *tri = ds->geo;
		if ( !tri->verts || !tri->indexes || tri->numIndexes < 3 || !tri->ambientCache ||
			 tri->ambientCache->tag != TAG_TEMP || decalMaterials.FindIndex( ds->material ) < 0 ) {
			continue;
		}
		const idRenderEntityLocal *def = ds->space->entityDef;
		if ( def && IsParticleModel( def->parms.hModel ) ) {
			continue;
		}
		// the stages that are on now
		quadStage_t stages[4];
		int numStages = 0;
		for ( int s = 0; s < ds->material->GetNumStages() && numStages < 4; s++ ) {
			const int r = QuadStageAt( ds->material, ds->shaderRegisters, s, stages[numStages] );
			quadsSkipped += r < 0;
			// a heat haze on a decal's triangles: not a flat quad to bend through
			numStages += r > 0 && stages[numStages].blend != D3E_QUAD_HAZE;
		}
		for ( int t = 0; t + 2 < tri->numIndexes && numStages; t += 3 ) {
			const idDrawVert *v[3];
			idVec3 p[3];
			for ( int k = 0; k < 3; k++ ) {
				const int index = tri->indexes[t + k];
				if ( index < 0 || index >= tri->numVerts ) {
					v[0] = NULL;
					break;
				}
				v[k] = tri->verts + index;
				R_LocalPointToGlobal( ds->space->modelMatrix, v[k]->xyz, p[k] );
			}
			if ( !v[0] ) {
				continue;
			}
			idVec3 normal = ( p[1] - p[0] ).Cross( p[2] - p[0] );
			if ( normal.Normalize() < 1e-6f ) {
				continue;
			}
			if ( normal * ( eye - ( p[0] + p[1] + p[2] ) * ( 1.0f / 3.0f ) ) < 0.0f ) {
				normal = -normal;	// off the side the view sees
			}
			float vc[4];
			for ( int c = 0; c < 4; c++ ) {
				vc[c] = ( v[0]->color[c] + v[1]->color[c] + v[2]->color[c] ) * ( 1.0f / ( 3.0f * 255.0f ) );
			}
			const float raw[4][2] = {
				{ v[0]->st[0], v[0]->st[1] }, { v[1]->st[0], v[1]->st[1] },
				{ v[2]->st[0], v[2]->st[1] }, { v[2]->st[0], v[2]->st[1] } };
			for ( int s = 0; s < numStages; s++ ) {
				const quadStage_t &qs = stages[s];
				const idVec3 lift = normal * ( D3E_DECAL_LIFT + s * D3E_DECAL_STAGE_LIFT );
				const idVec3 corner[4] = { p[0] + lift, p[1] + lift, p[2] + lift, p[2] + lift };
				float color[4], st[4][2];
				QuadStageColor( qs, vc, color );
				QuadStageST( qs, raw, st );
				if ( !AddQuad( corner, color, qs.image, qs.blend, D3E_QUAD_DECAL, "", qs.clamp ? D3E_QUADF_CLAMP : 0, st ) ) {
					return;
				}
			}
		}
	}
}

/*
BREAKABLE GLASS (Q2RTX, 2026-12-01). Matt, admin: "There is more glass in the
map admin that isn't being drawn. it's breakable glass I saw bullet holes in
it floating", and of a pane shot out, "There was also supposed to be glass
here". A func_fracture (spawnclass idBrittleFracture, game/BrittleFracture.cpp)
breaks its .proc model's first surface into shards at spawn and draws them
itself: its render model is one it makes, "_BrittleFracture_Snapshot_" - the
shards where they are, at the world's origin, remade by its callback - which
no file holds, so the host drew nothing but the bullet holes on it.

Whole - every shard where it began (all of its corners in the pane's bounds,
their area the pane's own) - it goes to the host as the pane's .proc model
(its entity's name) where the map stands it, which the host keeps for the game
(bsp_d3.c engine_draws) and draws as the glass it is, with its holes on it (the
snapshot's decal surface, CaptureDecalTris). A model the callback has not made
yet (not seen since it spawned, or since a load) is taken as whole. Broken, the
shards that are left and those falling go as quads (CaptureShards): each
triangle its stages as the host can draw them (the heat haze that bends what
is behind) and, for the glass's maskcolor + cube map reflection, which no quad
can be, its editor image added at d3e_shardShine times its fade.

d3e_fractureGlass 0: as before (not drawn).
*/
static idCVar d3e_fractureGlass( "d3e_fractureGlass", "1", CVAR_RENDERER | CVAR_BOOL,
	"breakable glass (func_fracture) drawn: whole as its pane's model, broken as shards (1)" );
static idCVar d3e_shardShine( "d3e_shardShine", "0.3", CVAR_RENDERER | CVAR_FLOAT,
	"how bright a broken pane's shards shine: their glass's image added at this times their fade" );
static idCVar d3e_shardTris( "d3e_shardTris", "1", CVAR_RENDERER | CVAR_BOOL,
	"a broken pane's shards go to the host as triangles, drawn as glass and kept (1); 0 = as quads (before)" );

static const char *const fractureSnapshotName = "_BrittleFracture_Snapshot_";

struct fracturePane_t {
	idStr		name;		// its .proc model, its entity's name
	idVec3		origin;		// where the map stands it
	idMat3		axis;
	idBounds	bounds;		// in the world
	float		area;		// its first surface's, the glass the game broke up
};
static idList<fracturePane_t>		fracturePanes;
static const idRenderWorldLocal *	fracturePanesWorld;
static idStr						fracturePanesMap;

// the map's breakable panes, found once a map
static void FindFracturePanes( const idRenderWorldLocal *world ) {
	if ( world == fracturePanesWorld && !fracturePanesMap.Icmp( world->mapName ) ) {
		return;
	}
	fracturePanesWorld = world;
	fracturePanesMap = world->mapName;
	fracturePanes.Clear();
	if ( !gameEdit ) {
		return;
	}
	for ( int i = 0; i < world->localModels.Num(); i++ ) {
		const idRenderModel *model = world->localModels[i];
		if ( !model || !model->Name() || model->Name()[0] == '_' || model->NumSurfaces() < 1 ) {
			continue;	// the areas ("_area<n>")
		}
		const idDict *args = gameEdit->MapGetEntityDict( model->Name() );
		if ( !args ) {
			continue;
		}
		idStr spawnclass = args->GetString( "spawnclass" );
		if ( !spawnclass.Length() ) {
			const idDict *def = gameEdit->FindEntityDefDict( args->GetString( "classname" ), false );
			if ( def ) {
				spawnclass = def->GetString( "spawnclass" );
			}
		}
		if ( spawnclass.Icmp( "idBrittleFracture" ) ) {
			continue;
		}
		const modelSurface_t *surf = model->Surface( 0 );
		if ( !surf || !surf->geometry || !surf->geometry->verts || !surf->geometry->indexes ) {
			continue;
		}
		fracturePane_t pane;
		pane.name = model->Name();
		// as the game stands it (idGameEdit::ParseSpawnArgsToRenderEntity)
		pane.origin = args->GetVector( "origin" );
		if ( !args->GetMatrix( "rotation", "1 0 0 0 1 0 0 0 1", pane.axis ) ) {
			const float angle = args->GetFloat( "angle" );
			pane.axis = angle != 0.0f ? idAngles( 0.0f, angle, 0.0f ).ToMat3() : mat3_identity;
		}
		pane.bounds.Clear();
		pane.area = 0.0f;
		const srfTriangles_t *tri = surf->geometry;
		for ( int j = 0; j + 2 < tri->numIndexes; j += 3 ) {
			idVec3 p[3];
			for ( int k = 0; k < 3; k++ ) {
				p[k] = pane.origin + tri->verts[tri->indexes[j + k]].xyz * pane.axis;
				pane.bounds.AddPoint( p[k] );
			}
			pane.area += 0.5f * ( p[1] - p[0] ).Cross( p[2] - p[0] ).Length();
		}
		if ( pane.area > 0.0f ) {
			fracturePanes.Append( pane );
		}
	}
	if ( fracturePanes.Num() ) {
		common->DPrintf( "d3e: %d breakable panes in %s\n", fracturePanes.Num(), world->mapName.c_str() );
	}
}

// a fracture's pane: the one its shards' bounds overlap the most; NULL none
static const fracturePane_t *FracturePaneFor( const idRenderWorldLocal *world, const idRenderEntityLocal *def ) {
	FindFracturePanes( world );
	idBounds b = def->parms.bounds;		// the world's: its origin is the world's (idBrittleFracture::Present)
	if ( b.IsCleared() ) {
		return NULL;
	}
	b.ExpandSelf( 1.0f );
	const fracturePane_t *best = NULL;
	float bestVolume = 0.0f;
	for ( int i = 0; i < fracturePanes.Num(); i++ ) {
		idBounds p = fracturePanes[i].bounds;
		p.ExpandSelf( 1.0f );
		if ( !b.IntersectsBounds( p ) ) {
			continue;
		}
		const float volume = b.Intersect( p ).GetVolume();
		if ( volume > bestVolume ) {
			bestVolume = volume;
			best = &fracturePanes[i];
		}
	}
	return best;
}

static idCVar d3e_fractureLog( "d3e_fractureLog", "0", CVAR_RENDERER | CVAR_BOOL,
	"print a breakable pane's state each time it changes: its shards' corners, area against the pane's" );

// whole: every shard where it began - all their corners in the pane, their
// area the pane's - or not made yet (not seen since it spawned or was loaded)
static bool FractureWhole( const idRenderEntityLocal *def, const fracturePane_t &pane ) {
	const idRenderModel *model = def->parms.hModel;
	int verts = -1, outside = 0;
	float area = 0.0f;
	bool whole = true;
	if ( model->NumSurfaces() > 0 ) {
		const srfTriangles_t *tri = model->Surface( 0 )->geometry;
		verts = tri && tri->verts ? tri->numVerts : 0;
		idBounds inside = pane.bounds;
		inside.ExpandSelf( 0.5f );
		// three corners of its own a triangle (UpdateRenderEntity), its back the same three
		for ( int v = 0; v + 2 < verts; v += 3 ) {
			const idVec3 &a = tri->verts[v].xyz, &b = tri->verts[v + 1].xyz, &c = tri->verts[v + 2].xyz;
			outside += !inside.ContainsPoint( a ) || !inside.ContainsPoint( b ) || !inside.ContainsPoint( c );
			area += 0.5f * ( b - a ).Cross( c - a ).Length();
		}
		whole = verts >= 3 && !outside && area >= pane.area * 0.998f;	// none left: not whole
	}
	if ( d3e_fractureLog.GetBool() ) {
		static idList<int> logged;		// per entityDef: its last state's hash
		const int key = ( whole ? 1 : 2 ) + verts * 4 + outside * 7919;
		if ( def->index >= 0 ) {
			while ( logged.Num() <= def->index ) {
				logged.Append( 0 );
			}
			if ( logged[def->index] != key ) {
				logged[def->index] = key;
				common->Printf( "d3e fracture %s (entity %d): %s, %d corners (%d triangles outside), area %.0f of %.0f\n",
								pane.name.c_str(), def->index, whole ? "whole" : "broken", verts, outside, area, pane.area );
			}
		}
	}
	return whole;
}

// what the host draws a breakable pane as: its pane's model, or NULL (shards)
static const fracturePane_t *FractureDrawnWhole( const idRenderWorldLocal *world, const idRenderEntityLocal *def ) {
	if ( !d3e_fractureGlass.GetBool() || !def || !def->parms.hModel ||
		 idStr::Cmp( def->parms.hModel->Name(), fractureSnapshotName ) ) {
		return NULL;
	}
	const fracturePane_t *pane = FracturePaneFor( world, def );
	return pane && FractureWhole( def, *pane ) ? pane : NULL;
}

// a broken pane's shards, as quads (BREAKABLE GLASS)
static void CaptureShards( const viewDef_t *viewDef ) {
	if ( !d3e_fractureGlass.GetBool() || d3e_shardTris.GetBool() ) {
		return;		// (as triangles: GLASS SHARDS, below)
	}
	const float shine = Max( 0.0f, d3e_shardShine.GetFloat() );
	for ( int i = 0; i < viewDef->numDrawSurfs; i++ ) {
		const drawSurf_t *ds = viewDef->drawSurfs[i];
		if ( !ds || !ds->geo || !ds->material || !ds->space || !ds->shaderRegisters ) {
			continue;
		}
		const idRenderEntityLocal *def = ds->space->entityDef;
		const idRenderModel *model = def ? def->parms.hModel : NULL;
		if ( !model || idStr::Cmp( model->Name(), fractureSnapshotName ) || model->NumSurfaces() < 1 ||
			 ds->geo != model->Surface( 0 )->geometry ) {
			continue;		// not a pane's glass (its holes are decals: CaptureDecalTris)
		}
		if ( FractureDrawnWhole( viewDef->renderWorld, def ) ) {
			continue;		// the host draws the pane
		}
		const srfTriangles_t *tri = ds->geo;
		if ( !tri->verts || tri->numVerts < 3 ) {
			continue;
		}
		// the stages the host can draw (its heat haze), and its shine
		quadStage_t stages[4];
		int numStages = 0;
		for ( int s = 0; s < ds->material->GetNumStages() && numStages < 4; s++ ) {
			const int r = QuadStageAt( ds->material, ds->shaderRegisters, s, stages[numStages] );
			quadsSkipped += r < 0;
			numStages += r > 0;
		}
		idStr shineImage;
		const bool shines = shine > 0.0f && QuadImageName( ds->material->GetEditorImage(), shineImage );
		for ( int v = 0; v + 2 < tri->numVerts; v += 3 ) {
			idVec3 p[3];
			for ( int k = 0; k < 3; k++ ) {
				R_LocalPointToGlobal( ds->space->modelMatrix, tri->verts[v + k].xyz, p[k] );
			}
			const idVec3 corner[4] = { p[0], p[1], p[2], p[2] };
			// its fade (and the entity's colour) is its vertex colour
			float vc[4];
			for ( int c = 0; c < 4; c++ ) {
				vc[c] = tri->verts[v].color[c] * ( 1.0f / 255.0f );
			}
			const float raw[4][2] = {
				{ tri->verts[v].st[0], tri->verts[v].st[1] }, { tri->verts[v + 1].st[0], tri->verts[v + 1].st[1] },
				{ tri->verts[v + 2].st[0], tri->verts[v + 2].st[1] }, { tri->verts[v + 2].st[0], tri->verts[v + 2].st[1] } };
			for ( int s = 0; s < numStages; s++ ) {
				float color[4], st[4][2];
				QuadStageColor( stages[s], vc, color );
				QuadStageST( stages[s], raw, st );
				if ( !AddQuad( corner, color, stages[s].image, stages[s].blend, D3E_QUAD_DEFORM, "",
							   stages[s].clamp ? D3E_QUADF_CLAMP : 0, st, &stages[s] ) ) {
					return;
				}
			}
			if ( shines ) {
				const float color[4] = { vc[0] * vc[3] * shine, vc[1] * vc[3] * shine, vc[2] * vc[3] * shine, 1.0f };
				quadStage_t plain;
				plain.clamp = false;
				plain.hasMatrix = false;
				float st[4][2];
				QuadStageST( plain, raw, st );
				if ( !AddQuad( corner, color, shineImage, D3E_QUAD_ADD, D3E_QUAD_DEFORM, "", 0, st ) ) {
					return;
				}
			}
		}
	}
}

/*
GLASS SHARDS (version 30, d3engine.h d3e_shard_t). Matt, 2026-12-05: "I am not
sure I saw the broken glass effect when the glass was broken ... the glass
disapeared but there should be shards of glass, in the original game they
disapear but can we keep them in this port so the glass stays on the floor?"
The quads above drew a broken pane's shards as its heat haze and a faint added
shine - next to nothing - and Doom 3 fades a fallen shard from 2 s and takes it
away at 5 s. Now every triangle of every broken pane's shards goes to the host
as it is (client/doom3.c GLASS SHARDS draws them as the pane's glass and keeps
the fallen ones where they came to rest). Every broken pane's, in view or not:
the front end makes a pane's snapshot only for a view that has it, so for one
out of view it is made here, as the front end would (its callback, which makes
nothing twice in a tic) - a shard that comes to rest behind you is seen to.
Before the entities, so a pane that broke out of view is not also drawn whole
in the same scene.

d3e_shardTris 0: the quads, as before.
*/
#define D3E_MAX_SHARDS	16384		// triangles a scene

static idList<d3e_shard_t>	sceneShards;
static idList<char>			shardText;			// the materials' names
static idList<int>			shardTextOffsets;	// per shard, into shardText

static void CaptureShardTris( const viewDef_t *viewDef ) {
	sceneShards.SetNum( 0, false );
	shardText.SetNum( 0, false );
	shardTextOffsets.SetNum( 0, false );
	scene.num_shards = 0;
	scene.shards = NULL;
	if ( !d3e_fractureGlass.GetBool() || !d3e_shardTris.GetBool() ) {
		return;
	}
	const idRenderWorldLocal *world = viewDef->renderWorld;
	const renderView_t &rv = viewDef->renderView;
	for ( int i = 0; i < world->entityDefs.Num() && sceneShards.Num() < D3E_MAX_SHARDS; i++ ) {
		idRenderEntityLocal *def = world->entityDefs[i];
		if ( !def || !def->parms.hModel || idStr::Cmp( def->parms.hModel->Name(), fractureSnapshotName ) ) {
			continue;
		}
		const bool inView = def->index >= 0 && def->index < inViewByIndex.Num() && inViewByIndex[def->index];
		if ( !inView && def->parms.callback ) {
			def->parms.callback( &def->parms, &rv );
		}
		if ( FractureDrawnWhole( world, def ) ) {
			continue;		// the host draws the pane
		}
		const idRenderModel *model = def->parms.hModel;
		if ( model->NumSurfaces() < 1 ) {
			continue;
		}
		const modelSurface_t *surf = model->Surface( 0 );
		const srfTriangles_t *tri = surf->geometry;
		if ( !tri || !tri->verts || tri->numVerts < 3 || !surf->shader ) {
			continue;
		}
		const int text = shardText.Num();
		const char *name = surf->shader->GetName();
		const int len = (int)strlen( name ) + 1;
		shardText.SetNum( text + len, false );
		memcpy( shardText.Ptr() + text, name, len );
		const renderEntity_t &parms = def->parms;
		// three corners of its own a triangle (idBrittleFracture::
		// UpdateRenderEntity), its back the same three
		for ( int v = 0; v + 2 < tri->numVerts && sceneShards.Num() < D3E_MAX_SHARDS; v += 3 ) {
			idVec3 p[3];
			for ( int k = 0; k < 3; k++ ) {
				p[k] = parms.origin + tri->verts[v + k].xyz * parms.axis;
			}
			idVec3 n = tri->verts[v].normal * parms.axis;
			const idVec3 cross = ( p[1] - p[0] ).Cross( p[2] - p[0] );
			if ( n.Normalize() < 0.5f || cross.LengthSqr() < 1e-8f ) {
				continue;
			}
			const int order[3] = { 0, cross * n >= 0.0f ? 1 : 2, cross * n >= 0.0f ? 2 : 1 };
			d3e_shard_t s;
			memset( &s, 0, sizeof( s ) );
			for ( int k = 0; k < 3; k++ ) {
				const idDrawVert &dv = tri->verts[v + order[k]];
				for ( int c = 0; c < 3; c++ ) {
					s.corner[k][c] = p[order[k]][c];
				}
				s.st[k][0] = dv.st[0];
				s.st[k][1] = dv.st[1];
			}
			for ( int c = 0; c < 3; c++ ) {
				s.normal[c] = n[c];
			}
			s.fade = tri->verts[v].color[3] * ( 1.0f / 255.0f );
			s.pane = def->index;
			sceneShards.Append( s );
			shardTextOffsets.Append( text );
		}
	}
	// the list is done growing: now the names can be pointed at
	for ( int i = 0; i < sceneShards.Num(); i++ ) {
		sceneShards[i].material = shardText.Ptr() + shardTextOffsets[i];
	}
	scene.num_shards = sceneShards.Num();
	scene.shards = sceneShards.Num() ? sceneShards.Ptr() : NULL;
}

static void CaptureEffects( const viewDef_t *viewDef ) {
	sceneQuads.SetNum( 0, false );
	quadText.SetNum( 0, false );
	quadTextOffsets.SetNum( 0, false );
	quadSystemOffsets.SetNum( 0, false );
	quadMaskOffsets.SetNum( 0, false );
	quadsSkipped = 0;
	// what lasts a moment before what stays (2026-12-01): the list ends at
	// D3E_MAX_QUADS, and decals came first - every bullet hole and blood splat
	// cut into its triangles, 542 quads after one second of the machine gun
	// at a wall (d3host, alphalabs1) - so a long fight's marks could leave no
	// room for a shot's blood or the gun's flash; now old marks go instead
	CaptureParticles( viewDef );
	CaptureDeforms( viewDef );
	CaptureHolograms( viewDef );
	CaptureParticlesOutOfView( viewDef );	// after the view's own: PARTICLES OUT OF VIEW
	CaptureShards( viewDef );		// BREAKABLE GLASS: a broken pane's
	if ( d3e_decalTris.GetBool() ) {
		CaptureDecalTris( viewDef );
	} else {
		CaptureDecals( viewDef );
	}
	// the lists are done growing: now the names can be pointed at
	for ( int i = 0; i < sceneQuads.Num(); i++ ) {
		sceneQuads[i].image = quadText.Ptr() + quadTextOffsets[i];
		sceneQuads[i].system = quadText.Ptr() + quadSystemOffsets[i];
		sceneQuads[i].mask = quadText.Ptr() + quadMaskOffsets[i];
	}
	scene.num_quads = sceneQuads.Num();
	scene.quads = sceneQuads.Num() ? sceneQuads.Ptr() : NULL;
}

/*
===============================================================================

WOUNDS (version 21, d3engine.h d3e_wound_t)

Matt, 2026-12-01: "I believe doom3 monsters get blood spots on the actual
monster where you shoot them. That should be implemented." Doom 3 projects a
wound onto the body a shot hits (game/Entity.cpp idAnimatedEntity::
AddLocalDamageEffect: the damage def's mtr_wound_flesh - textures/decals/
hurt02, GL_DST_COLOR GL_ZERO, "if ( parm7 == 0 )" - 20 units across, along
the shot through the whole body). The renderer keeps it with the model
(renderer/ModelOverlay.cpp): the triangles of the posed model the square
covers, each vertex given its (s, t) in it, so the wound moves with the
vertices; up to 16 of a material's on a body, the oldest going first.

The host poses the models itself (from the joints), so each wound triangle
goes to it as the .md5mesh's own vertices - its mesh, whose number is the
surface's id (idRenderModelMD5 makes surface id i of mesh i), and the
vertices as the file numbers them: Doom 3 keeps them in order and only adds
copies at mirrored seams after them (R_BuildDeformInfo), each given here as
the vertex it copies (srfTriangles_t mirroredVerts). The overlay's list is
private to it: read through a struct of its shape.

d3e_wounds 0: none.
===============================================================================
*/
static idCVar d3e_wounds( "d3e_wounds", "1", CVAR_RENDERER | CVAR_BOOL,
	"the wounds on the bodies in view go to the host (1)" );

struct d3eOverlayPeek_t {
	idList<overlayMaterial_t *>	materials;
};
typedef char d3eOverlayPeekSize_t[ sizeof( d3eOverlayPeek_t ) == sizeof( idRenderModelOverlay ) ? 1 : -1 ];

#define D3E_MAX_WOUNDS	8192		// triangles a scene

static idList<d3e_wound_t>		sceneWounds;
static idList<int>				sceneWoundText;	// per wound, its image's name in sceneText

static void CaptureWounds( const idRenderEntityLocal *def, int entity, const viewDef_t *viewDef ) {
	// the posed model the overlay was cut from (made when it was last seen)
	const idRenderModel *posed = def->dynamicModel;
	if ( !d3e_wounds.GetBool() || !def->overlay || !posed ) {
		return;
	}
	const d3eOverlayPeek_t *overlay = reinterpret_cast<const d3eOverlayPeek_t *>( def->overlay );
	for ( int m = 0; m < overlay->materials.Num(); m++ ) {
		const overlayMaterial_t *om = overlay->materials[m];
		if ( !om || !om->material || !om->surfaces.Num() ) {
			continue;
		}
		const idMaterial *material = om->material;
		quadRegisters.SetNum( Max( material->GetNumRegisters(), 1 ), false );
		float *regs = quadRegisters.Ptr();
		material->EvaluateRegisters( regs, def->parms.shaderParms, viewDef, def->parms.referenceSound );
		// its first stage drawn now: hurt02's is off once parm7 is set
		quadStage_t qs;
		int found = 0;
		for ( int s = 0; s < material->GetNumStages() && !found; s++ ) {
			found = QuadStageAt( material, regs, s, qs, true );
		}
		if ( found <= 0 || qs.blend == D3E_QUAD_HAZE ) {
			continue;
		}
		// an overlay's vertices have no colour of their own (AddOverlaySurfacesToModel clears them)
		static const float noColor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		float color[4];
		QuadStageColor( qs, noColor, color );
		const int text = AddText( qs.image.c_str() );
		for ( int s = 0; s < om->surfaces.Num(); s++ ) {
			const overlaySurface_t *os = om->surfaces[s];
			if ( !os || !os->verts || !os->indexes ) {
				continue;
			}
			const srfTriangles_t *tri = NULL;
			for ( int k = 0; k < posed->NumSurfaces() && !tri; k++ ) {
				const modelSurface_t *surf = posed->Surface( k );
				if ( surf && surf->id == os->surfaceId ) {
					tri = surf->geometry;
				}
			}
			if ( !tri ) {
				continue;	// that mesh is not drawn now (a skin hides it)
			}
			const int mirrored = tri->mirroredVerts ? tri->numMirroredVerts : 0;
			const int firstMirrored = tri->numVerts - mirrored;
			for ( int t = 0; t + 2 < os->numIndexes; t += 3 ) {
				if ( sceneWounds.Num() >= D3E_MAX_WOUNDS ) {
					return;
				}
				d3e_wound_t w;
				memset( &w, 0, sizeof( w ) );
				w.entity = entity;
				w.mesh = os->surfaceId;
				bool ok = true;
				for ( int k = 0; k < 3 && ok; k++ ) {
					const int i = os->indexes[t + k];
					if ( i < 0 || i >= os->numVerts ) {
						ok = false;
						break;
					}
					const overlayVertex_t &ov = os->verts[i];
					int v = ov.vertexNum;
					if ( v >= firstMirrored && v < tri->numVerts ) {
						v = tri->mirroredVerts[v - firstMirrored];
					}
					ok = v >= 0 && v < firstMirrored;
					w.vert[k] = v;
					w.st[k][0] = ov.st[0];
					w.st[k][1] = ov.st[1];
					if ( qs.hasMatrix ) {
						w.st[k][0] = qs.matrix[0] * ov.st[0] + qs.matrix[1] * ov.st[1] + qs.matrix[2];
						w.st[k][1] = qs.matrix[3] * ov.st[0] + qs.matrix[4] * ov.st[1] + qs.matrix[5];
					}
				}
				if ( !ok ) {
					continue;
				}
				w.blend = qs.blend;
				for ( int c = 0; c < 4; c++ ) {
					w.color[c] = idMath::ClampFloat( 0.0f, 1.0f, color[c] );
				}
				w.flags = qs.clamp ? D3E_QUADF_CLAMP : 0;
				sceneWounds.Append( w );
				sceneWoundText.Append( text );
			}
		}
	}
}

/*
THE WAY TO THE VIEW (version 25, d3e_entity_t.route). Matt, 2026-12-02, in
mc_underground: Nvidia Flow 1.7-2.3 ms of GPU and ~1 ms of CPU with nothing of
it on screen - "There is a flow fire simulation in the next room behind the
door". The host blew a fire jet or a steam vent (client/doom3.c VENT STEAM,
FIRE JETS) whenever it stood within d3_steam_range of the view, shut doors and
walls between or not. Now every entity carries its route: how far the view is
from it through the portals a shut door does not block - a closed door sets
PS_BLOCK_VIEW on its portal (game/Mover.cpp SetPortalState), and clears it as
it starts to open, so what is beyond gets going while the door opens. The
areas are walked nearest first from the view's, each reached at the centre of
the portal the way came in by; an entity's route is its area's plus the
straight line from there. Its area is the one its origin is in, or - its origin
in a wall - the nearest of those its model's bounds reach (a particle system's
bounds can reach through a wall into the view's area, so they come second).
*/
static idList<float>	routeLength;	// per area: from the view, through open portals; < 0: no way
static idList<idVec3>	routeEntry;		// per area: where the way came into it
static bool				routeKnown;		// the view is in an area: routes; else straight lines

typedef struct {
	float	length;
	int		area;
} routeStep_t;
static idList<routeStep_t>	routeHeap;		// the areas still to walk from, nearest on top

static void RoutePush( float length, int area ) {
	routeStep_t step = { length, area };
	int at = routeHeap.Append( step );
	while ( at > 0 ) {
		const int up = ( at - 1 ) / 2;
		if ( routeHeap[up].length <= routeHeap[at].length ) {
			break;
		}
		const routeStep_t t = routeHeap[up];
		routeHeap[up] = routeHeap[at];
		routeHeap[at] = t;
		at = up;
	}
}

static routeStep_t RoutePop( void ) {
	const routeStep_t top = routeHeap[0];
	const int last = routeHeap.Num() - 1;
	routeHeap[0] = routeHeap[last];
	routeHeap.SetNum( last, false );
	int at = 0;
	for ( ;; ) {
		const int l = at * 2 + 1, r = l + 1;
		int least = at;
		if ( l < last && routeHeap[l].length < routeHeap[least].length ) {
			least = l;
		}
		if ( r < last && routeHeap[r].length < routeHeap[least].length ) {
			least = r;
		}
		if ( least == at ) {
			break;
		}
		const routeStep_t t = routeHeap[least];
		routeHeap[least] = routeHeap[at];
		routeHeap[at] = t;
		at = least;
	}
	return top;
}

static void FloodRoutes( const idRenderWorldLocal *world, const idVec3 &view ) {
	const int n = world->numPortalAreas;
	routeLength.SetNum( n, false );
	routeEntry.SetNum( n, false );
	for ( int i = 0; i < n; i++ ) {
		routeLength[i] = -1.0f;
	}
	routeHeap.SetNum( 0, false );
	const int start = world->PointInArea( view );
	routeKnown = start >= 0 && start < n && world->portalAreas;
	if ( !routeKnown ) {
		return;
	}
	routeLength[start] = 0.0f;
	routeEntry[start] = view;
	RoutePush( 0.0f, start );
	while ( routeHeap.Num() ) {
		const routeStep_t step = RoutePop();
		if ( step.length > routeLength[step.area] ) {
			continue;       // walked already, by a shorter way
		}
		for ( const portal_t *p = world->portalAreas[step.area].portals; p; p = p->next ) {
			if ( p->intoArea < 0 || p->intoArea >= n || !p->w ||
				 ( p->doublePortal && ( p->doublePortal->blockingBits & PS_BLOCK_VIEW ) ) ) {
				continue;
			}
			const idVec3 centre = p->w->GetCenter();
			const float length = step.length + ( centre - routeEntry[step.area] ).Length();
			float &have = routeLength[p->intoArea];
			if ( have < 0.0f || length < have ) {
				have = length;
				routeEntry[p->intoArea] = centre;
				RoutePush( length, p->intoArea );
			}
		}
	}
}

static float RouteVia( int area, const idVec3 &origin ) {
	if ( area < 0 || area >= routeLength.Num() || routeLength[area] < 0.0f ) {
		return -1.0f;
	}
	return routeLength[area] + ( origin - routeEntry[area] ).Length();
}

static float EntityRoute( const idRenderWorldLocal *world, const idRenderEntityLocal *def, const idVec3 &origin,
						  const idVec3 &view ) {
	if ( !routeKnown ) {
		return ( origin - view ).Length();
	}
	const int area = world->PointInArea( origin );
	if ( area >= 0 ) {
		return RouteVia( area, origin );
	}
	float best = -1.0f;
	for ( const areaReference_t *ref = def->entityRefs; ref; ref = ref->ownerNext ) {
		const float length = ref->area ? RouteVia( ref->area->areaNum, origin ) : -1.0f;
		if ( length >= 0.0f && ( best < 0.0f || length < best ) ) {
			best = length;
		}
	}
	return best;
}

void D3E_CaptureView( const viewDef_t *viewDef ) {
	// a view drawn for a file: the picture's, not the player's
	if ( shotCapturing ) {
		if ( !shotViewTaken && viewDef && !viewDef->isSubview && viewDef->viewEntitys && viewDef->renderWorld &&
			 viewDef->renderWorld->mapName.Length() ) {
			CopyView( &shotView, viewDef->renderView );
			shotMap = viewDef->renderWorld->mapName;
			shotViewTaken = true;
		}
		return;
	}

	// the player's view: the first 3D view that is not a mirror's, a remote
	// camera's or a GUI's (2D views have no viewEntitys) - nor a world of a
	// GUI's own, with no map: the main menu's spinning Mars (its renderDef,
	// ui/RenderWindow.cpp) is drawn while the menu is up, and it was taken
	// for the player's view
	if ( sceneViewTaken || !viewDef || viewDef->isSubview || !viewDef->viewEntitys || !viewDef->renderWorld ||
		 !viewDef->renderWorld->mapName.Length() ) {
		return;
	}
	sceneViewTaken = true;

	const renderView_t &rv = viewDef->renderView;
	const idRenderWorldLocal *world = viewDef->renderWorld;

	scene.frame++;
	scene.has_view = 1;
	idStr::Copynz( sceneMap, world->mapName.c_str(), sizeof( sceneMap ) );
	scene.map = sceneMap;

	CopyView( &scene.view, rv );

	// pictures asked for on another map are not of this one
	bool dropped = false;
	for ( int i = pendingShots.Num() - 1; i >= 0; i-- ) {
		if ( pendingShots[i].map.Icmp( world->mapName ) ) {
			pendingShots.RemoveIndex( i );
			dropped = true;
		}
	}
	if ( dropped ) {
		ExportShots();
	}

	// the ways from the view to every area (THE WAY TO THE VIEW)
	FloodRoutes( world, rv.vieworg );

	// which entities the portal flow reached (a viewEntity with an empty
	// scissor was only made to cast a shadow into the view)
	inViewByIndex.SetNum( world->entityDefs.Num(), false );
	if ( inViewByIndex.Num() ) {
		memset( inViewByIndex.Ptr(), 0, inViewByIndex.Num() );
	}
	for ( const viewEntity_t *ve = viewDef->viewEntitys; ve; ve = ve->next ) {
		const idRenderEntityLocal *def = ve->entityDef;
		if ( def && def->index >= 0 && def->index < inViewByIndex.Num() && !ve->scissorRect.IsEmpty() ) {
			inViewByIndex[def->index] = 1;
		}
	}

	// the broken panes' glass, before their entities (GLASS SHARDS)
	CaptureShardTris( viewDef );

	sceneEntities.SetNum( 0, false );
	sceneJoints.SetNum( 0, false );
	sceneText.SetNum( 0, false );
	sceneJointOffsets.SetNum( 0, false );
	sceneTextOffsets.SetNum( 0, false );
	sceneWounds.SetNum( 0, false );
	sceneWoundText.SetNum( 0, false );

	for ( int i = 0; i < world->entityDefs.Num(); i++ ) {
		const idRenderEntityLocal *def = world->entityDefs[i];
		if ( !def ) {
			continue;
		}
		const renderEntity_t &parms = def->parms;
		const idRenderModel *model = parms.hModel;
		if ( !model || model->IsDefaultModel() || model->IsStaticWorldModel() ) {
			continue;   // the .proc's areas: the host has them
		}
		// drawn only in some other view (a remote camera's)
		if ( parms.allowSurfaceInViewID && parms.allowSurfaceInViewID != rv.viewID ) {
			continue;
		}

		d3e_entity_t e;
		memset( &e, 0, sizeof( e ) );
		e.kind = ModelKind( model );
		e.entity_num = parms.entityNum;
		e.index = def->index;
		for ( int j = 0; j < 3; j++ ) {
			e.origin[j] = parms.origin[j];
		}
		CopyAxis( e.axis, parms.axis );
		for ( int j = 0; j < 12; j++ ) {
			e.shader_parms[j] = parms.shaderParms[j];
		}
		e.route = EntityRoute( world, def, parms.origin, rv.vieworg );
		if ( def->index >= 0 && def->index < inViewByIndex.Num() && inViewByIndex[def->index] ) {
			e.flags |= D3E_ENT_IN_VIEW;
		}
		if ( parms.weaponDepthHack ) {
			e.flags |= D3E_ENT_WEAPON;
		}
		if ( parms.noShadow ) {
			e.flags |= D3E_ENT_NO_SHADOW;
		}
		if ( parms.suppressSurfaceInViewID && parms.suppressSurfaceInViewID == rv.viewID ) {
			e.flags |= D3E_ENT_NOT_IN_VIEW;
		}

		// a breakable pane still whole: its own model where the map stands it
		// (BREAKABLE GLASS)
		const fracturePane_t *wholePane = FractureDrawnWhole( world, def );
		if ( wholePane ) {
			e.kind = D3E_MODEL_STATIC;
			for ( int j = 0; j < 3; j++ ) {
				e.origin[j] = wholePane->origin[j];
			}
			CopyAxis( e.axis, wholePane->axis );
		}

		sceneTextOffsets.Append( AddText( wholePane ? wholePane->name.c_str() : model->Name() ) );
		sceneTextOffsets.Append( parms.customSkin ? AddText( parms.customSkin->GetName() ) : -1 );
		sceneTextOffsets.Append( parms.customShader ? AddText( parms.customShader->GetName() ) : -1 );

		/* YOUR OWN MODELS ARE POSED EVERY FRAME (Matt, 2026-12-05, mars_city2's
		   washroom mirror: "the player weapon is still showing up wrong in
		   mirrors" - the reflection's hands empty, the gun lying on the floor
		   beside him). renderEntity.joints is the animator's own array, and
		   Doom 3 poses it (idAnimator::CreateFrame) only from the render
		   callback, when a view draws the model (R_EntityDefDynamicModel).
		   What is hidden from your view - your body, head and the gun in your
		   hands (suppressSurfaceInViewID) - only a mirror's or a camera's view
		   ever drew, and r_skipSubviews 1 (d3_gl_front_end 0, 2026-12-04) draws
		   none. The body was posed anyway (the game reads its hand to carry
		   the gun), but the world gun's own joints stayed as they were: d3host
		   at that mirror, with subviews, the gun's mesh in the hands (z 123 to
		   138); with r_skipSubviews 1 at the same origin, 40 to 50 units off,
		   flat at z 97 to 102. So for those the callback is issued here, as
		   the front end would; CreateFrame does nothing twice in one frame. */
		if ( e.kind == D3E_MODEL_MD5 && ( e.flags & D3E_ENT_NOT_IN_VIEW ) && parms.callback ) {
			idRenderEntityLocal *pose = const_cast<idRenderEntityLocal *>( def );
			pose->parms.callback( &pose->parms, &rv );
		}

		if ( e.kind == D3E_MODEL_MD5 && parms.joints && parms.numJoints > 0 ) {
			sceneJointOffsets.Append( sceneJoints.Num() );
			int at = sceneJoints.Num();
			sceneJoints.SetNum( at + parms.numJoints * 12, false );
			for ( int j = 0; j < parms.numJoints; j++ ) {
				memcpy( sceneJoints.Ptr() + at + j * 12, parms.joints[j].ToFloatPtr(), 12 * sizeof( float ) );
			}
			e.num_joints = parms.numJoints;
		} else {
			sceneJointOffsets.Append( -1 );
		}
		// its wounds (version 21), a body in view's
		if ( e.kind == D3E_MODEL_MD5 && e.num_joints && ( e.flags & D3E_ENT_IN_VIEW ) ) {
			CaptureWounds( def, sceneEntities.Num(), viewDef );
		}

		sceneEntities.Append( e );
	}

	// the lists are done growing: now the pointers can be made
	for ( int i = 0; i < sceneEntities.Num(); i++ ) {
		d3e_entity_t &e = sceneEntities[i];
		const int *t = sceneTextOffsets.Ptr() + i * 3;
		e.model = t[0] >= 0 ? sceneText.Ptr() + t[0] : "";
		e.skin = t[1] >= 0 ? sceneText.Ptr() + t[1] : NULL;
		e.shader = t[2] >= 0 ? sceneText.Ptr() + t[2] : NULL;
		e.joints = sceneJointOffsets[i] >= 0 ? sceneJoints.Ptr() + sceneJointOffsets[i] : NULL;
		if ( !e.joints ) {
			e.num_joints = 0;
		}
	}

	scene.num_entities = sceneEntities.Num();
	scene.entities = sceneEntities.Ptr();
	for ( int i = 0; i < sceneWounds.Num(); i++ ) {
		sceneWounds[i].image = sceneText.Ptr() + sceneWoundText[i];
	}
	scene.num_wounds = sceneWounds.Num();
	scene.wounds = sceneWounds.Num() ? sceneWounds.Ptr() : NULL;

	// the view weapon's lights: idWeapon's muzzleFlash, lightId
	// LIGHTID_VIEW_MUZZLE_FLASH (100, game/Weapon.h) + the player's entity
	// number - the flashlight's beam, a gun's flash. Its frustum through its
	// axis into the world, as R_DeriveLightData places it.
	sceneLights.SetNum( 0, false );
	for ( int i = 0; i < world->lightDefs.Num(); i++ ) {
		const idRenderLightLocal *def = world->lightDefs[i];
		if ( !def ) {
			continue;
		}
		const renderLight_t &lp = def->parms;
		// version 15: and its untagged lights only the player's view has - the
		// plasma gun's nozzle glow at its canisters (idWeapon::UpdateNozzleFx),
		// the light a gun's display throws (guiLight)
		const bool tagged = lp.lightId >= 100 && lp.lightId < 100 + 32;	// 32: MAX_CLIENTS (game/Game_local.h)
		const bool firstPerson = lp.lightId == 0 && lp.allowLightInViewID > 0 && lp.pointLight;
		if ( !tagged && !firstPerson ) {
			continue;
		}
		d3e_light_t &l = sceneLights.Alloc();
		memset( &l, 0, sizeof( l ) );
		const idVec3 t = lp.axis[0] * lp.target[0] + lp.axis[1] * lp.target[1] + lp.axis[2] * lp.target[2];
		const idVec3 r = lp.axis[0] * lp.right[0] + lp.axis[1] * lp.right[1] + lp.axis[2] * lp.right[2];
		const idVec3 u = lp.axis[0] * lp.up[0] + lp.axis[1] * lp.up[1] + lp.axis[2] * lp.up[2];
		for ( int k = 0; k < 3; k++ ) {
			l.origin[k] = lp.origin[k];
			l.radius[k] = lp.lightRadius[k];
			l.target[k] = t[k];
			l.right[k] = r[k];
			l.up[k] = u[k];
			l.color[k] = lp.shaderParms[SHADERPARM_RED + k];
		}
		l.point = lp.pointLight ? 1 : 0;
		l.id = lp.lightId;
		l.shader = def->lightShader ? def->lightShader->GetName() : "";
		// version 14: as bright as its material makes it now - a gun's flash
		// (weapons.mtr muzzleflash: muzzleflashtable[(time + parm4) * 4 * parm3]
		// times its colour) fades over the flash, and is 0 once it is over
		const idMaterial *shader = def->lightShader;
		if ( shader && shader->GetNumStages() > 0 ) {
			quadRegisters.SetNum( Max( shader->GetNumRegisters(), 1 ), false );
			float *regs = quadRegisters.Ptr();
			shader->EvaluateRegisters( regs, lp.shaderParms, viewDef, lp.referenceSound );
			for ( int s = 0; s < shader->GetNumStages(); s++ ) {
				const shaderStage_t *stage = shader->GetStage( s );
				if ( !regs[stage->conditionRegister] ) {
					continue;
				}
				for ( int k = 0; k < 3; k++ ) {
					l.shade[k] = Max( regs[stage->color.registers[k]], 0.0f );
				}
				break;
			}
		}
	}
	scene.num_lights = sceneLights.Num();
	scene.lights = sceneLights.Ptr();

	// the world lights' sounds (version 13): what a light's material reads as
	// "sound", as R_AddLightSurfaces evaluates it - its referenceSound's
	// CurrentAmplitude (a fluorescent tube flickering with its hum)
	sceneLightSounds.SetNum( 0, false );
	for ( int i = 0; i < world->lightDefs.Num(); i++ ) {
		const idRenderLightLocal *def = world->lightDefs[i];
		if ( !def || !def->parms.referenceSound ) {
			continue;
		}
		if ( def->parms.lightId >= 100 && def->parms.lightId < 100 + 32 ) {	// the view weapon's (above)
			continue;
		}
		d3e_light_sound_t &s = sceneLightSounds.Alloc();
		for ( int k = 0; k < 3; k++ ) {
			s.origin[k] = def->parms.origin[k];
		}
		s.amplitude = def->parms.referenceSound->CurrentAmplitude();
	}
	scene.num_light_sounds = sceneLightSounds.Num();
	scene.light_sounds = sceneLightSounds.Ptr();

	// the lights of a spectrum (version 17), lit or not, and how lit now
	sceneSpectrumLights.SetNum( 0, false );
	for ( int i = 0; i < world->lightDefs.Num(); i++ ) {
		const idRenderLightLocal *def = world->lightDefs[i];
		if ( !def || !def->lightShader || def->lightShader->Spectrum() == 0 ) {
			continue;
		}
		const renderLight_t &lp = def->parms;
		d3e_spectrum_light_t &l = sceneSpectrumLights.Alloc();
		memset( &l, 0, sizeof( l ) );
		for ( int k = 0; k < 3; k++ ) {
			l.origin[k] = lp.origin[k];
			l.radius[k] = lp.lightRadius[k];
			l.color[k] = lp.shaderParms[SHADERPARM_RED + k];
		}
		l.spectrum = def->lightShader->Spectrum();
		const idMaterial *shader = def->lightShader;
		if ( shader->GetNumStages() > 0 ) {
			quadRegisters.SetNum( Max( shader->GetNumRegisters(), 1 ), false );
			float *regs = quadRegisters.Ptr();
			shader->EvaluateRegisters( regs, lp.shaderParms, viewDef, lp.referenceSound );
			for ( int s = 0; s < shader->GetNumStages(); s++ ) {
				const shaderStage_t *stage = shader->GetStage( s );
				if ( !regs[stage->conditionRegister] ) {
					continue;
				}
				for ( int k = 0; k < 3; k++ ) {
					l.shade[k] = Max( regs[stage->color.registers[k]], 0.0f );
				}
				break;
			}
		}
	}
	scene.num_spectrum_lights = sceneSpectrumLights.Num();
	scene.spectrum_lights = sceneSpectrumLights.Ptr();

	// every world light as it is now (version 18): the client follows the
	// map's scripted lights with them, and lights what rides a moving thing
	sceneWorldLights.SetNum( 0, false );
	for ( int i = 0; i < world->lightDefs.Num(); i++ ) {
		const idRenderLightLocal *def = world->lightDefs[i];
		if ( !def || !def->lightShader ) {
			continue;
		}
		const renderLight_t &lp = def->parms;
		if ( ( lp.lightId >= 100 && lp.lightId < 100 + 32 ) ||
			 ( lp.lightId == 0 && lp.allowLightInViewID > 0 && lp.pointLight ) ) {
			continue;	// the view weapon's (version 8's list has them, as above)
		}
		d3e_world_light_t &l = sceneWorldLights.Alloc();
		memset( &l, 0, sizeof( l ) );
		for ( int k = 0; k < 3; k++ ) {
			l.origin[k] = lp.origin[k];
			l.color[k] = lp.shaderParms[SHADERPARM_RED + k];
		}
		if ( lp.pointLight ) {
			l.flags |= D3E_WLF_POINT;
			for ( int k = 0; k < 3; k++ ) {
				l.radius[k] = lp.lightRadius[k];
			}
		} else {
			const float len = Max( lp.target.Length(), Max( lp.right.Length(), lp.up.Length() ) );
			l.radius[0] = l.radius[1] = l.radius[2] = len;
		}
		if ( lp.noShadows ) {
			l.flags |= D3E_WLF_NOSHADOWS;
		}
		const idMaterial *shader = def->lightShader;
		idStr::Copynz( l.material, shader->GetName(), sizeof( l.material ) );
		idStr::ToLower( l.material );
		if ( shader->GetNumStages() > 0 ) {
			quadRegisters.SetNum( Max( shader->GetNumRegisters(), 1 ), false );
			float *regs = quadRegisters.Ptr();
			shader->EvaluateRegisters( regs, lp.shaderParms, viewDef, lp.referenceSound );
			for ( int s = 0; s < shader->GetNumStages(); s++ ) {
				const shaderStage_t *stage = shader->GetStage( s );
				if ( !regs[stage->conditionRegister] ) {
					continue;
				}
				for ( int k = 0; k < 3; k++ ) {
					l.shade[k] = Max( regs[stage->color.registers[k]], 0.0f );
				}
				break;
			}
		}
	}
	// version 32: the game's global shader parms (a map script's power level)
	for ( int k = 0; k < 8; k++ ) {
		scene.globals[k] = viewDef->renderView.shaderParms[k];
	}
	scene.num_world_lights = sceneWorldLights.Num();
	scene.world_lights = sceneWorldLights.Ptr();
	// the GUI screens the front end drew for this view (d3e_gui.cpp)
	D3E_GetGuis( &scene.num_guis, &scene.guis );
	// its particles and decals (EFFECTS)
	CaptureEffects( viewDef );
}
