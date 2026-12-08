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
GUI SCREENS (Q2RTX, 2026-11-27)

Doom 3 draws a GUI on a surface - a console, a door panel, the video on a
monitor - by redrawing the GUI into its 2D model (idGuiModel: triangles in
the GUI's 640 x 480 space, each run with a material) and laying that model
over the surface. The host's renderer is a path tracer that wants a texture
instead, so D3E_CaptureGui, called by R_RenderGuiSurf (d3e_guisurf.cpp) right
after the GUI drew, rasterizes the 2D model here on the CPU into an image per
surface, which the scene export hands over (d3e_gui_t).

The rasterizer does what the GL back end did with each material stage
(tr_render.cpp RB_STD_T_RenderShaderPasses) for a GUI: the stage's condition
and colour from the material's registers, with the GUI's colour as the
entity parms; its image, or the cinematic's frame for the time; the texture
matrix; vertex colours; the alpha test; the blend factors and colour masks;
and it skips what GL skipped (an add of black, a blend at alpha 0). Lit
stages (diffusemap...) are skipped - there are no lights in a GUI - and so
are fragment-program stages.

A GUI is full of layers over the whole screen (backgrounds, scan lines,
glare: mars_city1's consoles draw 9 to 12 screens' worth of pixels), so it is
drawn in spans - the attributes stepped along each row, a pixel's four
channels at once (SSE2) - by worker threads (d3e_guiThreads), off the
engine's thread. The first version, a pixel at a time on the engine's thread,
took 98 ms for mars_city1's intro screen and held the game to 9 tics a
second; the spans take about 26 ms for a console, on a worker.

A GUI that is on screen is drawn at most d3e_guiRate times a second; the
host is told (serial) only when the pixels changed.

The screen (the HUD, the PDA, menus, the cursor) is one picture at
d3e_screenScale times 640 x 480: its rows are split into a band for each
worker, which all draw it at once (each band only its own rows), and its job
goes to them at the frame's buffer swap, when its 2D is all there. On one
worker, the PDA at 1280 x 960 came a few times a second while the game ran
fast (Matt, 2026-11-28: "Frame rate on the PDA is really slow ... the UI's
feel terrible").
*/

// before idlib, which redefines the C string functions the STL headers name
#include <unordered_map>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
#include <emmintrin.h>

#include "sys/platform.h"
#include "renderer/GuiModel.h"
#include "renderer/Image.h"
#include "renderer/Material.h"
#include "renderer/Cinematic.h"
#include "renderer/RenderWorld_local.h"
#include "renderer/tr_local.h"
#include "framework/Session_local.h"

#include "doom3/d3engine.h"

void D3E_GuiBeginFrame( void );
void D3E_CaptureGui( const drawSurf_t *drawSurf, idGuiModel *model );
void D3E_GetGuis( int *num, const d3e_gui_t **guis );
void D3E_CaptureScreen( const viewDef_t *view );
void D3E_GetScreen( const unsigned char **rgba, int *width, int *height, int *serial, int *frame, int *covered );
int D3E_SceneFrame( void );		// d3e_scene.cpp
bool D3E_HostWantsLoading( void );	// d3e_main.cpp
void D3E_HostLoading( const unsigned char *rgba, int width, int height );

static idCVar d3e_loadingRate( "d3e_loadingRate", "30", CVAR_RENDERER | CVAR_INTEGER,
	"while a map loads, its loading screen goes to the host at most this many times a second (0 = never: the window holds what it showed)" );
static idCVar d3e_guiRate( "d3e_guiRate", "30", CVAR_RENDERER | CVAR_INTEGER,
	"GUI screens are drawn for the host at most this many times a second (0 = every frame)" );
static idCVar d3e_guiThreads( "d3e_guiThreads", "0", CVAR_RENDERER | CVAR_INTEGER,
	"worker threads that draw the GUI screens (0 = a quarter of the processor's, at most 8); read once" );
static idCVar d3e_screenRate( "d3e_screenRate", "60", CVAR_RENDERER | CVAR_INTEGER,
	"the 2D over the view - HUD, PDA, cursor, fades - is drawn for the host at most this many times a second (0 = every frame)" );
static idCVar d3e_screenScale( "d3e_screenScale", "2", CVAR_RENDERER | CVAR_INTEGER | CVAR_ARCHIVE,
	"the 2D over the view is drawn at this many times Doom 3's 640 x 480 (1 = Doom 3's): what the host stretches over its view keeps more of its detail, the HUD at d3e_hudScale most of all", 1, 4 );
static idCVar d3e_guiStats( "d3e_guiStats", "0", CVAR_RENDERER | CVAR_INTEGER,
	"print how long each GUI screen took to draw (2: and each stage's pixels)" );
static idCVar d3e_guiBands( "d3e_guiBands", "0", CVAR_RENDERER | CVAR_INTEGER,
	"GUI screens in the world are drawn in this many bands of rows, each by whichever worker is free (0 = one a worker, 1 = whole, as before): short tasks, so the 2D over the view - queued first - never waits long behind them" );
static idCVar d3e_guiWorlds( "d3e_guiWorlds", "1", CVAR_RENDERER | CVAR_BOOL,
	"a GUI's own 3D view (a renderDef: the main menu's Mars, which zooms in) drawn into the screen where the GUI put it, lit by its light as Doom 3 lit it; 0 = left out, as before" );

#define GUI_W			640
#define GUI_H			480
#define MAX_GUI_SLOTS	64
#define MAX_GUI_THREADS	8

// idGuiModel's own lists, which it keeps private: the same members in the
// same order (renderer/GuiModel.h)
struct d3eGuiModelLists {
	guiModelSurface_t *			surf;
	idList<guiModelSurface_t>	surfaces;
	idList<glIndex_t>			indexes;
	idList<idDrawVert>			verts;
};
static_assert( sizeof( d3eGuiModelLists ) == sizeof( idGuiModel ), "idGuiModel's members changed" );

/*
===============================================================================

IMAGES ON THE CPU

===============================================================================
*/

struct cpuImage_t {
	int				width, height;
	const byte *	rgba;			// top row first
	bool			clamp;
};

static std::unordered_map<const idImage *, cpuImage_t> cpuImages;
static const byte	whitePixel[4] = { 255, 255, 255, 255 };
static const byte	blackPixel[4] = { 0, 0, 0, 255 };

// an image's pixels, loaded the first time they are asked for (the renderer
// keeps none: its GL is a null one)
static const cpuImage_t *CpuImage( const idImage *image ) {
	auto found = cpuImages.find( image );
	if ( found != cpuImages.end() ) {
		return &found->second;
	}
	cpuImage_t ci;
	ci.clamp = image->repeat != TR_REPEAT;
	byte *pic = NULL;
	int w = 0, h = 0;
	const char *name = image->imgName.c_str();
	if ( name[0] && name[0] != '_' ) {
		R_LoadImageProgram( name, &pic, &w, &h, NULL );
	}
	if ( pic && w > 0 && h > 0 ) {
		ci.width = w;
		ci.height = h;
		ci.rgba = pic;			// kept for the engine's life
	} else {
		if ( pic ) {
			R_StaticFree( pic );
		}
		// "_black", "_scratch"...: black; "_white", "_default", a missing file: white
		const bool black = !idStr::Icmpn( name, "_black", 6 ) || !idStr::Icmpn( name, "_scratch", 8 );
		ci.width = ci.height = 1;
		ci.rgba = black ? blackPixel : whitePixel;
	}
	return &( cpuImages[image] = ci );
}

/*
A file was written again (d3e_scene.cpp: a picture of a view, an objective's
camera shot): whatever image was loaded from it loads again the next time it
is drawn. Engine thread only, between frames - where CpuImage is called. Its
old pixels are kept, not freed: a job the workers have may still be reading
them (stageDraw_t holds the pointer), and they are one small picture each.
*/
/*
GUI SCROLLBARS (Matt, 2026-11-29: "on PDA ... I can't scroll down to read the
rest of the emails"). A list's or a text box's scrollbar is as wide as its
image (idListWindow/idEditWindow::InitScroller: guis/assets/scrollbarv), a
slider's thumb as big as its own (idSliderWindow) - sizes the renderer only
knows for an image it has loaded, and this one loads none (its GL is a null
one): all 0, so the email's scrollbar was 0 wide, nothing to see or drag.
Doom 3 had these loaded at start-up (image_preload, the main menu's lists),
before any map's GUIs: here their sizes, from their pixels, once the engine is
up (d3e_init) - the startup map loads after it, its PDA with it.
*/
void D3E_GuiSizeScrollbars( void ) {
	static const char *const names[] = {
		"guis/assets/scrollbarv.tga", "guis/assets/scrollbarh.tga", "guis/assets/scrollbar_thumb.tga",
	};
	for ( int i = 0; i < (int)( sizeof( names ) / sizeof( names[0] ) ); i++ ) {
		const idMaterial *mat = declManager->FindMaterial( names[i] );
		const shaderStage_t *stage = mat ? mat->GetStage( 0 ) : NULL;
		idImage *image = stage ? stage->texture.image : NULL;
		if ( !image || image->uploadWidth > 0 ) {
			continue;
		}
		const cpuImage_t *ci = CpuImage( image );
		if ( ci->rgba == whitePixel || ci->rgba == blackPixel ) {
			continue;		// no file
		}
		image->uploadWidth = ci->width;
		image->uploadHeight = ci->height;
		common->Printf( "Doom 3 GUI: %s is %d x %d\n", image->imgName.c_str(), ci->width, ci->height );
	}
}

void D3E_GuiForgetImage( const char *path ) {
	idStr wanted = path;
	wanted.BackSlashesToSlashes();
	wanted.StripFileExtension();
	for ( auto it = cpuImages.begin(); it != cpuImages.end(); ) {
		idStr name = it->first->imgName;
		name.BackSlashesToSlashes();
		name.StripFileExtension();
		if ( !name.Icmp( wanted ) ) {
			it = cpuImages.erase( it );
		} else {
			++it;
		}
	}
}

/*
===============================================================================

THE RASTERIZER

===============================================================================
*/

enum { BLEND_REPLACE, BLEND_ALPHA, BLEND_ADD, BLEND_OTHER };

// one stage of one run of the GUI model, ready to draw
struct stageDraw_t {
	cpuImage_t			image;
	float				color[4];
	int					vertexColor;	// stageVertexColor_t
	bool				hasMatrix;
	float				matrix[2][3];
	bool				alphaTest;
	float				alphaRef;
	int					srcBlend, dstBlend;
	int					blend;			// BLEND_*
	int					cull;			// cullType_t: the side GL drew (DrawTriangle)
	bool				writeColor[4];
	int					firstVert, firstIndex, numIndexes;	// in its job's lists
	int					pixels;			// drawn (d3e_guiStats): its bands' sum, when the job is taken
	const char *		name;			// its material's
};


static inline int FloorInt( float f ) {
	int i = (int)f;
	return f < (float)i ? i - 1 : i;
}

static inline int Wrap( int i, int n ) {
	i %= n;
	return i < 0 ? i + n : i;
}

// a texel as four floats, 0..255
static inline __m128 Texel( const byte *p ) {
	int bits;
	memcpy( &bits, p, 4 );
	const __m128i zero = _mm_setzero_si128();
	__m128i v = _mm_cvtsi32_si128( bits );
	v = _mm_unpacklo_epi8( v, zero );
	v = _mm_unpacklo_epi16( v, zero );
	return _mm_cvtepi32_ps( v );
}

// bilinear, as GL_LINEAR, 0..1
static inline __m128 Sample( const cpuImage_t &im, float s, float t ) {
	float x = s * im.width - 0.5f;
	float y = t * im.height - 0.5f;
	// NaN, or far enough out that FloorInt overflows to INT_MAX and skips the
	// wrap below (a read anywhere): the texel at 0 (the !( ) is NaN's way in)
	if ( !( x > -1e7f && x < 1e7f ) ) {
		x = 0.0f;
	}
	if ( !( y > -1e7f && y < 1e7f ) ) {
		y = 0.0f;
	}
	int x0 = FloorInt( x ), y0 = FloorInt( y );
	const float fx = x - x0, fy = y - y0;
	int x1 = x0 + 1, y1 = y0 + 1;
	if ( x0 < 0 || x1 >= im.width ) {
		if ( im.clamp ) {
			x0 = idMath::ClampInt( 0, im.width - 1, x0 );
			x1 = idMath::ClampInt( 0, im.width - 1, x1 );
		} else {
			x0 = Wrap( x0, im.width );
			x1 = Wrap( x1, im.width );
		}
	}
	if ( y0 < 0 || y1 >= im.height ) {
		if ( im.clamp ) {
			y0 = idMath::ClampInt( 0, im.height - 1, y0 );
			y1 = idMath::ClampInt( 0, im.height - 1, y1 );
		} else {
			y0 = Wrap( y0, im.height );
			y1 = Wrap( y1, im.height );
		}
	}
	const byte *r0 = im.rgba + y0 * im.width * 4;
	const byte *r1 = im.rgba + y1 * im.width * 4;
	const __m128 p00 = Texel( r0 + x0 * 4 ), p10 = Texel( r0 + x1 * 4 );
	const __m128 p01 = Texel( r1 + x0 * 4 ), p11 = Texel( r1 + x1 * 4 );
	const __m128 vfx = _mm_set1_ps( fx ), vfy = _mm_set1_ps( fy );
	const __m128 top = _mm_add_ps( p00, _mm_mul_ps( _mm_sub_ps( p10, p00 ), vfx ) );
	const __m128 bottom = _mm_add_ps( p01, _mm_mul_ps( _mm_sub_ps( p11, p01 ), vfx ) );
	const __m128 v = _mm_add_ps( top, _mm_mul_ps( _mm_sub_ps( bottom, top ), vfy ) );
	return _mm_mul_ps( v, _mm_set1_ps( 1.0f / 255.0f ) );
}

// a GL blend factor for one channel (c: 0-2 colour, 3 alpha)
static inline float SrcFactor( int bits, const float *src, const float *dst, int c ) {
	switch ( bits ) {
	case GLS_SRCBLEND_ZERO:					return 0.0f;
	case GLS_SRCBLEND_ONE:					return 1.0f;
	case GLS_SRCBLEND_DST_COLOR:			return dst[c];
	case GLS_SRCBLEND_ONE_MINUS_DST_COLOR:	return 1.0f - dst[c];
	case GLS_SRCBLEND_SRC_ALPHA:			return src[3];
	case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA:	return 1.0f - src[3];
	case GLS_SRCBLEND_DST_ALPHA:			return dst[3];
	case GLS_SRCBLEND_ONE_MINUS_DST_ALPHA:	return 1.0f - dst[3];
	case GLS_SRCBLEND_ALPHA_SATURATE:		return c == 3 ? 1.0f : Min( src[3], 1.0f - dst[3] );
	}
	return 1.0f;
}

static inline float DstFactor( int bits, const float *src, const float *dst, int c ) {
	switch ( bits ) {
	case GLS_DSTBLEND_ZERO:					return 0.0f;
	case GLS_DSTBLEND_ONE:					return 1.0f;
	case GLS_DSTBLEND_SRC_COLOR:			return src[c];
	case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR:	return 1.0f - src[c];
	case GLS_DSTBLEND_SRC_ALPHA:			return src[3];
	case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA:	return 1.0f - src[3];
	case GLS_DSTBLEND_DST_ALPHA:			return dst[3];
	case GLS_DSTBLEND_ONE_MINUS_DST_ALPHA:	return 1.0f - dst[3];
	}
	return 0.0f;
}

#define NUM_ATTRS	6		// s t r g b a

/*
One row's span of a triangle: count pixels from dst, attributes a[] at the
first one's centre stepping by da[] a pixel. SOLID: the image is one texel,
already in the colour.

dst is GL's colour and alpha, blended as GL blended them: a GUI writes a mask
into the alpha (maskcolor) and draws through it (GL_DST_ALPHA) - the intro
console's static fades out that way (gui/static).

COVERAGE is kept apart, in cov[]: how much of the pixel the GUI has drawn
over, from 0 (the surface under it shows: almost every GUI material has
nothing of its own under the GUI, so Doom 3 showed what was behind) to 1.
Drawn opaque it is 1; blended by alpha a, a over what was there; added, its
brightest channel over what was there; any other blend that writes colour,
its source factor over what was there (none for a multiply). The host cuts a
screen out where it is under a half (vkpt material.c apply_d3_gui: the black
square round a round screen, Matt 2026-11-28) and lays the 2D over its view
by it. On 11-28 it was first kept IN the alpha channel - which the static's
mask needs: it stopped fading (Matt: "the snow on screen was supposed to fade
out to show the ship approaching the planet").
*/
template<int BLEND, bool VARYING, bool SOLID>
static void DrawSpan( const stageDraw_t &sd, float *dst, float *cov, int count, float *a, const float *da ) {
	float s = a[0], t = a[1];
	__m128 col = _mm_setr_ps( a[2], a[3], a[4], a[5] );
	const __m128 dcol = _mm_setr_ps( da[2], da[3], da[4], da[5] );
	const __m128 zero = _mm_setzero_ps(), one = _mm_set1_ps( 1.0f );
	for ( int i = 0; i < count; i++, dst += 4, cov++ ) {
		__m128 src;
		if ( SOLID ) {
			src = col;
		} else {
			src = _mm_mul_ps( Sample( sd.image, s, t ), col );
			s += da[0];
			t += da[1];
		}
		if ( VARYING ) {
			col = _mm_add_ps( col, dcol );
		}
		const float sa = _mm_cvtss_f32( _mm_shuffle_ps( src, src, _MM_SHUFFLE( 3, 3, 3, 3 ) ) );
		if ( sd.alphaTest && sa <= sd.alphaRef ) {
			continue;
		}
		if ( BLEND == BLEND_REPLACE ) {
			_mm_storeu_ps( dst, _mm_min_ps( _mm_max_ps( src, zero ), one ) );
			*cov = 1.0f;
		} else if ( BLEND == BLEND_ALPHA ) {
			if ( sa <= 0.0f ) {
				continue;
			}
			const __m128 a4 = _mm_set1_ps( sa );
			const __m128 d = _mm_loadu_ps( dst );
			const __m128 out = _mm_add_ps( _mm_mul_ps( src, a4 ), _mm_mul_ps( d, _mm_sub_ps( one, a4 ) ) );
			_mm_storeu_ps( dst, _mm_min_ps( _mm_max_ps( out, zero ), one ) );
			const float w = Min( 1.0f, sa );
			*cov += ( 1.0f - *cov ) * w;
		} else if ( BLEND == BLEND_ADD ) {
			const __m128 out = _mm_add_ps( src, _mm_loadu_ps( dst ) );
			_mm_storeu_ps( dst, _mm_min_ps( _mm_max_ps( out, zero ), one ) );
			float sf[4];
			_mm_storeu_ps( sf, src );
			const float bright = Min( 1.0f, Max( 0.0f, Max( sf[0], Max( sf[1], sf[2] ) ) ) );
			*cov += ( 1.0f - *cov ) * bright;
		} else {
			float sf[4], out[4];
			_mm_storeu_ps( sf, src );
			// how much of it lands, before dst changes
			float w = 0.0f;
			if ( sd.writeColor[0] || sd.writeColor[1] || sd.writeColor[2] ) {
				switch ( sd.srcBlend ) {
				case GLS_SRCBLEND_ONE:					w = Max( sf[0], Max( sf[1], sf[2] ) ); break;
				case GLS_SRCBLEND_SRC_ALPHA:			w = sa; break;
				case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA:	w = 1.0f - sa; break;
				case GLS_SRCBLEND_DST_ALPHA:			w = dst[3]; break;
				case GLS_SRCBLEND_ONE_MINUS_DST_ALPHA:	w = 1.0f - dst[3]; break;
				}
				w = Min( 1.0f, Max( 0.0f, w ) );
			}
			for ( int c = 0; c < 4; c++ ) {
				out[c] = sf[c] * SrcFactor( sd.srcBlend, sf, dst, c ) + dst[c] * DstFactor( sd.dstBlend, sf, dst, c );
			}
			for ( int c = 0; c < 4; c++ ) {
				if ( sd.writeColor[c] ) {
					dst[c] = out[c] < 0.0f ? 0.0f : out[c] > 1.0f ? 1.0f : out[c];
				}
			}
			*cov += ( 1.0f - *cov ) * w;
		}
	}
}

typedef void ( *spanFunc_t )( const stageDraw_t &, float *, float *, int, float *, const float * );

#define SPAN_FUNCS( blend ) \
	{ { DrawSpan<blend, false, false>, DrawSpan<blend, false, true> }, \
	  { DrawSpan<blend, true, false>, DrawSpan<blend, true, true> } }

static spanFunc_t SpanFunc( int blend, bool varying, bool solid ) {
	static const spanFunc_t funcs[4][2][2] = {
		SPAN_FUNCS( BLEND_REPLACE ),
		SPAN_FUNCS( BLEND_ALPHA ),
		SPAN_FUNCS( BLEND_ADD ),
		SPAN_FUNCS( BLEND_OTHER ),
	};
	return funcs[blend][varying ? 1 : 0][solid ? 1 : 0];
}

/*
A triangle into target (width x rows x 4 floats) and cover (width x rows,
DrawSpan), whose first row is row rowMin. A pixel is in it when its
centre is: on a left edge or a top one counts, on a right or a bottom one
does not, so the two triangles of a quad meet without drawing their diagonal
twice (which a blend would show).
*/
// rows rowMin to rowMax - 1 of it (a band); the pixels drawn
static int DrawTriangle( float *target, float *cover, int width, int rowMin, int rowMax, const stageDraw_t &sd,
						 const idDrawVert *v0, const idDrawVert *v1, const idDrawVert *v2 ) {
	const idDrawVert *v[3] = { v0, v1, v2 };
	const float x0 = v0->xyz.x, y0 = v0->xyz.y;
	const float e1x = v1->xyz.x - x0, e1y = v1->xyz.y - y0;
	const float e2x = v2->xyz.x - x0, e2y = v2->xyz.y - y0;
	const float area = e1x * e2y - e2x * e1y;
	if ( fabsf( area ) < 1e-6f ) {
		return 0;
	}
	/* The side GL culled: RB_STD_T_RenderShaderPasses sets GL_Cull from the
	   material for every GUI pass too, and a material is front-sided unless it
	   asks. A quad the right way round has area > 0 here (the GUI's 640 x 480,
	   y down; idDeviceContext's indexes 3 0 2, 2 0 1). One with a negative
	   width or height is a back face, which GL never drew - and the GUI code
	   makes them: idDeviceContext::ClippedCoords leaves a glyph wholly left
	   of (or above) its window's clip rect with a negative width (height),
	   from the clip edge outwards and its s t pushed past the glyph across the
	   font. The PDA audio log's "AUDIO LOG", scrolling out of its 42-unit
	   window, drew a run of garbled letters left of its box (Matt, 12-01). */
	if ( ( sd.cull == CT_FRONT_SIDED && area < 0.0f ) || ( sd.cull == CT_BACK_SIDED && area > 0.0f ) ) {
		return 0;
	}
	const float ymin = Min( y0, Min( v1->xyz.y, v2->xyz.y ) );
	const float ymax = Max( y0, Max( v1->xyz.y, v2->xyz.y ) );
	const int row0 = Max( rowMin, (int)ceilf( ymin - 0.5f ) );
	const int row1 = Min( rowMax, (int)ceilf( ymax - 0.5f ) );
	if ( row0 >= row1 ) {
		return 0;
	}
	int pixels = 0;

	// the attributes at the corners: the texture's s t, through the matrix,
	// and the colour, the stage's times the vertex's
	float attr[3][NUM_ATTRS];
	bool varying = false;
	for ( int k = 0; k < 3; k++ ) {
		float s = v[k]->st.x, t = v[k]->st.y;
		if ( sd.hasMatrix ) {
			const float s2 = s * sd.matrix[0][0] + t * sd.matrix[0][1] + sd.matrix[0][2];
			const float t2 = s * sd.matrix[1][0] + t * sd.matrix[1][1] + sd.matrix[1][2];
			s = s2;
			t = t2;
		}
		attr[k][0] = s;
		attr[k][1] = t;
		for ( int c = 0; c < 4; c++ ) {
			float col = sd.color[c];
			if ( sd.vertexColor != SVC_IGNORE ) {
				const float vc = v[k]->color[c] * ( 1.0f / 255.0f );
				col *= sd.vertexColor == SVC_MODULATE ? vc : 1.0f - vc;
			}
			attr[k][2 + c] = col;
		}
		if ( k && memcmp( attr[k] + 2, attr[0] + 2, 4 * sizeof( float ) ) ) {
			varying = true;
		}
	}
	// one texel: it is a colour, into the colour
	const bool solid = sd.image.width == 1 && sd.image.height == 1;
	if ( solid ) {
		for ( int k = 0; k < 3; k++ ) {
			for ( int c = 0; c < 4; c++ ) {
				attr[k][2 + c] *= sd.image.rgba[c] * ( 1.0f / 255.0f );
			}
		}
	}
	// their steps a pixel across and a row down
	const float inv = 1.0f / area;
	float ddx[NUM_ATTRS], ddy[NUM_ATTRS];
	for ( int i = 0; i < NUM_ATTRS; i++ ) {
		const float d1 = attr[1][i] - attr[0][i], d2 = attr[2][i] - attr[0][i];
		ddx[i] = ( d1 * e2y - d2 * e1y ) * inv;
		ddy[i] = ( d2 * e1x - d1 * e2x ) * inv;
	}
	if ( !varying ) {
		for ( int c = 2; c < NUM_ATTRS; c++ ) {
			ddx[c] = ddy[c] = 0.0f;
		}
	}

	// the edges, each as "inside" on one side of a line: sigma * (K - D x) >= 0,
	// with K = (bx - ax)(py - ay) + D ax and D = by - ay
	const float sigma = area > 0.0f ? 1.0f : -1.0f;
	struct { float ax, ay, bx, by, d; } edges[3];
	for ( int i = 0; i < 3; i++ ) {
		const idDrawVert *a = v[( i + 1 ) % 3], *b = v[( i + 2 ) % 3];
		edges[i].ax = a->xyz.x;
		edges[i].ay = a->xyz.y;
		edges[i].bx = b->xyz.x;
		edges[i].by = b->xyz.y;
		edges[i].d = b->xyz.y - a->xyz.y;
	}

	const spanFunc_t span = SpanFunc( sd.blend, varying, solid );
	for ( int row = row0; row < row1; row++ ) {
		const float py = row + 0.5f;
		float lo = -1e30f, hi = 1e30f;
		bool empty = false;
		for ( int i = 0; i < 3; i++ ) {
			const float d = edges[i].d;
			const float k = ( edges[i].bx - edges[i].ax ) * ( py - edges[i].ay ) + d * edges[i].ax;
			if ( d == 0.0f ) {
				if ( sigma * k < 0.0f ) {
					empty = true;
				}
			} else if ( sigma * d > 0.0f ) {
				hi = Min( hi, k / d );
			} else {
				lo = Max( lo, k / d );
			}
		}
		if ( empty ) {
			continue;
		}
		const int xs = Max( 0, (int)ceilf( lo - 0.5f ) );
		const int xe = Min( width, (int)ceilf( hi - 0.5f ) );
		if ( xs >= xe ) {
			continue;
		}
		float a[NUM_ATTRS];
		const float px = xs + 0.5f;
		for ( int i = 0; i < NUM_ATTRS; i++ ) {
			a[i] = attr[0][i] + ddx[i] * ( px - x0 ) + ddy[i] * ( py - y0 );
		}
		// target and cover hold the band's rows only (rowMin on)
		span( sd, target + ( ( row - rowMin ) * width + xs ) * 4, cover + ( row - rowMin ) * width + xs, xe - xs, a, ddx );
		pixels += xe - xs;
	}
	return pixels;
}

/*
===============================================================================

THE SCREENS

A screen (guiSlot_t) is drawn by a worker thread from a job: what the GUI drew
(its stages, and copies of its vertices and of any video frame), recorded by
D3E_CaptureGui on the engine's thread. A screen has one job at a time; while
it is being drawn the screen keeps what it showed, so a busy worker slows a
screen's updates, never the game. The new picture is taken in at the start
of a frame (D3E_GuiBeginFrame) - and the host told (serial) only if it
changed.

===============================================================================
*/

struct guiJob_t {
	std::vector<stageDraw_t>		draws;
	std::vector<idDrawVert>			verts;
	std::vector<glIndex_t>			indexes;
	std::vector<std::vector<byte>>	frames;		// the video frames drawn, copied
	int								numFrames;	// of frames, in use
	int								sceneFrame;	// the screen's: the scene frame it is the 2D of
};

struct guiSlot_t {
	bool				inUse;
	// the surface it is drawn on
	int					entityIndex;
	const idMaterial *	material;
	idVec3				localCenter;
	// what the host is given
	idStr				model;
	idStr				materialName;
	idVec3				origin;
	idVec3				center;
	byte *				rgba;			// width x height x 4: what it shows
	int					width, height;	// GUI_W x GUI_H; the screen's d3e_screenScale times that
	int					serial;
	int					lastDrawn;		// Sys_Milliseconds its last job was made
	int					lastFrame;		// the frame it was last seen in
	// the worker's
	guiJob_t			job;
	byte *				back;			// what the job draws into
	std::atomic<int>	state;			// SLOT_*
	double				drawMs;			// from queued to its last band done
	int					numSurfaces;
	// the job's rows in bands (QueueJob), each drawn by whichever worker is
	// free, in its own buffers
	int					numBands;
	std::atomic<int>	bandsLeft;
	std::vector<int>	bandPixels;		// [band * stages + stage] (d3e_guiStats)
	double				queuedAt;
	int					shownFrame;		// the screen's: the sceneFrame of what it shows
	// the screen's (API 26): its colours written straight, not over black; and
	// whether any pixel covers the view - the job's, and what it shows
	bool				straight;
	std::atomic<int>	covered;
	int					shownCovered;
};

enum { SLOT_IDLE, SLOT_QUEUED, SLOT_DONE };

static guiSlot_t	slots[MAX_GUI_SLOTS];
static d3e_gui_t	exported[MAX_GUI_SLOTS];
static int			numExported;
static int			guiFrame;

// the workers
static std::mutex				queueLock;
static std::condition_variable	queueSignal;
struct guiTask_t {
	guiSlot_t *	slot;
	int			band;
};
static std::deque<guiTask_t>	queue;
static int						numWorkers;
static int						liveWorkers;
static std::atomic<bool>		workersQuit;
// D3E_GuiShutdown ran: no worker starts again, no job is queued (the engine
// is freeing what they read)
static bool						guiClosed;

static void DrawJob( guiSlot_t *s, int band, std::vector<float> &targetBuf, std::vector<float> &coverBuf ) {
	guiJob_t &job = s->job;
	const int width = s->width, height = s->height;
	const int bands = Max( 1, s->numBands );
	const int rowMin = height * band / bands, rowMax = height * ( band + 1 ) / bands;
	// the band's rows, in the worker's own buffers (DrawTriangle: row rowMin
	// is their first): no band reads another's rows
	const int bandPixelsN = width * ( rowMax - rowMin );
	if ( (int)coverBuf.size() < bandPixelsN ) {
		targetBuf.resize( bandPixelsN * 4 );
		coverBuf.resize( bandPixelsN );
	}
	float *target = targetBuf.data(), *cover = coverBuf.data();
	// what is under the GUI: black, alpha 1 (as GL's framebuffer was:
	// dhewm3's r_fillWindowAlphaChan), and not covered (DrawSpan)
	for ( int i = 0; i < bandPixelsN; i++ ) {
		target[i * 4 + 0] = target[i * 4 + 1] = target[i * 4 + 2] = 0.0f;
		target[i * 4 + 3] = 1.0f;
		cover[i] = 0.0f;
	}
	const idDrawVert *verts = job.verts.data();
	const glIndex_t *indexes = job.indexes.data();
	const int numDraws = (int)job.draws.size();
	int *pixels = s->bandPixels.data() + band * numDraws;
	for ( int d = 0; d < numDraws; d++ ) {
		const stageDraw_t &sd = job.draws[d];
		if ( workersQuit.load( std::memory_order_relaxed ) ) {
			return;		// shutting down: the picture is never shown
		}
		const idDrawVert *v = verts + sd.firstVert;
		const glIndex_t *ix = indexes + sd.firstIndex;
		int drawn = 0;
		for ( int j = 0; j + 2 < sd.numIndexes; j += 3 ) {
			drawn += DrawTriangle( target, cover, width, rowMin, rowMax, sd, v + ix[j], v + ix[j + 1], v + ix[j + 2] );
		}
		pixels[d] = drawn;
	}
	// the colour, and the coverage as its alpha (d3e_gui_t, d3e_scene_t.screen_rgba)
	byte *out = s->back + rowMin * width * 4;
	if ( !s->straight ) {
		for ( int i = 0; i < bandPixelsN; i++ ) {
			out[i * 4 + 0] = (byte)( target[i * 4 + 0] * 255.0f + 0.5f );
			out[i * 4 + 1] = (byte)( target[i * 4 + 1] * 255.0f + 0.5f );
			out[i * 4 + 2] = (byte)( target[i * 4 + 2] * 255.0f + 0.5f );
			out[i * 4 + 3] = (byte)( Min( 1.0f, Max( 0.0f, cover[i] ) ) * 255.0f + 0.5f );
		}
		return;
	}
	/* THE SCREEN'S COLOURS STRAIGHT (API 26; Matt, 2026-12-03: CPU spikes
	   standing still). Composited over black, a colour is the coverage times
	   itself: the host divided it back out for its blend, over all 1280 x 960
	   pixels on its main thread at every new picture (1.4 ms, ~47 times a
	   second with the HUD up). Here, on the workers that drew the band, with
	   the host's own sums: the same bytes it made. And whether any pixel
	   covers, for screen_covered. */
	bool any = false;
	for ( int i = 0; i < bandPixelsN; i++ ) {
		const int a = (byte)( Min( 1.0f, Max( 0.0f, cover[i] ) ) * 255.0f + 0.5f );
		byte *o = out + i * 4;
		if ( !a ) {
			o[0] = o[1] = o[2] = o[3] = 0;
			continue;
		}
		any = true;
		for ( int c = 0; c < 3; c++ ) {
			const int premultiplied = (byte)( target[i * 4 + c] * 255.0f + 0.5f );
			o[c] = (byte)Min( 255, ( premultiplied * 255 + a / 2 ) / a );
		}
		o[3] = (byte)a;
	}
	if ( any ) {
		s->covered.store( 1 );
	}
}

static void Worker( void ) {
	std::vector<float> target, cover;		// grown to the largest job's (DrawJob)
	for ( ;; ) {
		guiTask_t task;
		{
			std::unique_lock<std::mutex> lock( queueLock );
			queueSignal.wait( lock, [] { return workersQuit || !queue.empty(); } );
			if ( workersQuit ) {
				break;
			}
			task = queue.front();
			queue.pop_front();
		}
		guiSlot_t *s = task.slot;
		DrawJob( s, task.band, target, cover );
		if ( s->bandsLeft.fetch_sub( 1 ) == 1 ) {
			s->drawMs = Sys_MillisecondsPrecise() - s->queuedAt;
			s->state.store( SLOT_DONE );
		}
	}
	std::lock_guard<std::mutex> lock( queueLock );
	liveWorkers--;
	queueSignal.notify_all();
}

static void StartWorkers( void ) {
	if ( numWorkers || guiClosed ) {
		return;
	}
	int n = d3e_guiThreads.GetInteger();
	if ( n <= 0 ) {
		n = (int)std::thread::hardware_concurrency() / 4;
	}
	n = idMath::ClampInt( 1, MAX_GUI_THREADS, n );
	std::lock_guard<std::mutex> lock( queueLock );
	workersQuit = false;
	for ( int i = 0; i < n; i++ ) {
		// detached: a joinable thread left at exit would end the process with
		// an error. D3E_GuiShutdown waits for them; each holds this DLL loaded
		// a moment longer, until it has returned (client/doom3.c THE DLL
		// REALLY GOES waits for that)
		std::thread( Worker ).detach();
		liveWorkers++;
	}
	numWorkers = n;
}

void D3E_GuiShutdown( void ) {
	const double t0 = Sys_MillisecondsPrecise();
	std::unique_lock<std::mutex> lock( queueLock );
	guiClosed = true;
	workersQuit = true;
	const int queued = (int)queue.size();
	queue.clear();
	queueSignal.notify_all();
	// every one gone before the engine frees the images and videos they read
	// (DrawJob stops at its next stage): a worker left drawing crashed the
	// game during Doom 3's shutdown, 2026-11-28
	const int live = liveWorkers;
	queueSignal.wait( lock, [] { return liveWorkers == 0; } );
	common->Printf( "Doom 3 GUI: %d workers stopped (%d jobs dropped) in %.1f ms\n", live, queued,
					Sys_MillisecondsPrecise() - t0 );
	numWorkers = 0;
}

// a finished job's picture, shown if it is new
static void TakeJob( guiSlot_t *s ) {
	if ( s->state.load() != SLOT_DONE ) {
		return;
	}
	if ( memcmp( s->back, s->rgba, s->width * s->height * 4 ) ) {
		byte *shown = s->rgba;
		s->rgba = s->back;
		s->back = shown;
		s->serial++;
		s->shownCovered = s->covered.load();
	}
	s->shownFrame = s->job.sceneFrame;
	if ( d3e_guiStats.GetInteger() ) {
		long pixels = 0;
		const int numDraws = (int)s->job.draws.size();
		for ( int d = 0; d < numDraws; d++ ) {
			stageDraw_t &sd = s->job.draws[d];
			sd.pixels = 0;
			for ( int b = 0; b < Max( 1, s->numBands ); b++ ) {
				sd.pixels += s->bandPixels[b * numDraws + d];
			}
			pixels += sd.pixels;
		}
		common->Printf( "gui %s on %s: %d surfaces, %d stages drawn, %.1f screens of pixels, %.2f ms (%d workers, %d bands)\n",
						s->materialName.c_str(), s->model.c_str(), s->numSurfaces, (int)s->job.draws.size(),
						pixels / (double)( s->width * s->height ), s->drawMs, numWorkers, Max( 1, s->numBands ) );
		if ( d3e_guiStats.GetInteger() > 1 ) {
			for ( const stageDraw_t &sd : s->job.draws ) {
				common->Printf( "  %7d px  %4dx%-4d blend %d%s  colour %.2f %.2f %.2f %.2f  %s\n", sd.pixels, sd.image.width,
								sd.image.height, sd.blend, sd.alphaTest ? " test" : "", sd.color[0], sd.color[1], sd.color[2],
								sd.color[3], sd.name );
			}
		}
	}
	s->state.store( SLOT_IDLE );
}

/* To the workers, its rows in this many bands (each drawn by whichever is
   free); first: ahead of every band already waiting. The 2D over the view
   goes first: queued behind the world's screens, a whole one each task (20 to
   40 ms on mars_city1), the HUD took 27 ms to draw its 0.1 screens of pixels
   (d3e_guiStats, 2026-11-28) - and the PDA and the game's other 2D too. */
static void QueueJob( guiSlot_t *s, int bands, bool first ) {
	if ( guiClosed ) {
		return;
	}
	bands = idMath::ClampInt( 1, Max( 1, s->height ), bands );
	s->numBands = bands;
	s->covered.store( 0 );
	s->bandsLeft.store( bands );
	s->bandPixels.assign( bands * s->job.draws.size(), 0 );
	s->queuedAt = Sys_MillisecondsPrecise();
	s->state.store( SLOT_QUEUED );
	{
		std::lock_guard<std::mutex> lock( queueLock );
		for ( int b = 0; b < bands; b++ ) {
			if ( first ) {
				queue.push_front( guiTask_t{ s, bands - 1 - b } );	// band 0 taken first
			} else {
				queue.push_back( guiTask_t{ s, b } );
			}
		}
	}
	if ( bands > 1 ) {
		queueSignal.notify_all();
	} else {
		queueSignal.notify_one();
	}
}

/*
===============================================================================

THE SCREEN (Q2RTX, 2026-11-28)

What Doom 3 draws in 2D over its view - the HUD and its crosshair, the PDA,
the GUI cursor, fades, blood on the screen - goes into its GUI model, which
becomes a 2D view of the 640 x 480 virtual screen (idGuiModel::
EmitFullScreen), drawn over the 3D one. The back end (d3e_backend.cpp) hands
every such view of a frame to D3E_CaptureScreen, which adds its surfaces to
one job, drawn by the workers as a GUI screen's is, into one image: the host
lays it over its view, its alpha the coverage (DrawSpan). Matt, 2026-11-27:
"The game just kind of stops rendering once you go to your PDA" - the PDA is
all 2D, and none of it was drawn.

The job is collected over a frame and queued at the start of the next.

===============================================================================
*/

static void AddSurface( guiJob_t &job, const guiModelSurface_t &surf, const viewDef_t *view );

static guiSlot_t	screenSlot;
static bool			screenCollecting;

void D3E_GuiBeginFrame( void ) {
	numExported = 0;
	guiFrame++;
	for ( int i = 0; i < MAX_GUI_SLOTS; i++ ) {
		if ( slots[i].inUse ) {
			TakeJob( &slots[i] );
		}
	}

	// the screen: the last picture, if it is done; the last frame's job to
	// the workers; this frame's to collect, if it is time
	if ( screenSlot.rgba ) {
		TakeJob( &screenSlot );
	}
	if ( screenCollecting ) {
		screenCollecting = false;
		screenSlot.job.sceneFrame = D3E_SceneFrame();
		StartWorkers();
		QueueJob( &screenSlot, numWorkers, true );
	}
	const int now = Sys_Milliseconds();
	const int rate = d3e_screenRate.GetInteger();
	if ( screenSlot.state.load() == SLOT_IDLE &&
		 ( !screenSlot.lastDrawn || rate <= 0 || now - screenSlot.lastDrawn >= 1000 / rate ) ) {
		// its size: d3e_screenScale's, when it is not drawing (a new size
		// shows nothing until its first picture is done)
		const int scale = idMath::ClampInt( 1, 4, d3e_screenScale.GetInteger() );
		if ( screenSlot.rgba && screenSlot.width != GUI_W * scale ) {
			Mem_Free( screenSlot.rgba );
			Mem_Free( screenSlot.back );
			screenSlot.rgba = screenSlot.back = NULL;
			screenSlot.serial++;
		}
		if ( !screenSlot.rgba ) {
			screenSlot.width = GUI_W * scale;
			screenSlot.height = GUI_H * scale;
			screenSlot.rgba = (byte *)Mem_ClearedAlloc( screenSlot.width * screenSlot.height * 4 );
			screenSlot.back = (byte *)Mem_ClearedAlloc( screenSlot.width * screenSlot.height * 4 );
			screenSlot.straight = true;		// API 26 (DrawJob)
			screenSlot.shownCovered = 0;	// all clear
			screenSlot.inUse = true;
			screenSlot.entityIndex = -1;
			screenSlot.model = "the screen";
			screenSlot.materialName = "2D";
		}
		screenSlot.lastDrawn = now;
		guiJob_t &job = screenSlot.job;
		job.draws.clear();
		job.verts.clear();
		job.indexes.clear();
		job.numFrames = 0;
		screenSlot.numSurfaces = 0;
		screenCollecting = true;
	}
}

/*
A command list of the engine's back end begins (d3e_backend.cpp): what the
screen has collected is dropped. Only a list that ends in a buffer swap - a
frame's, from EndFrame - is what the screen shows, and a frame's 2D is all in
it; a list without one is CaptureRenderToFile's (a savegame's preview: the
map's autosave), drawn for a file. Before this the job was all a frame of the
host's saw: a map's load draws its loading screen hundreds of times within
one, and it went into one job - 45,782 surfaces on mars_city1, which a worker
drew for many seconds while the screen stood still, the intro's fade to black
never shown (Matt, 2026-11-28: "you see an area somewhere in the map before
it switches to the intro cut scene").
*/
static void ScreenDrop( void ) {
	if ( !screenCollecting ) {
		return;
	}
	guiJob_t &job = screenSlot.job;
	job.draws.clear();
	job.verts.clear();
	job.indexes.clear();
	job.numFrames = 0;
	screenSlot.numSurfaces = 0;
}

/*
THE LOADING SCREEN (Q2RTX, 2026-11-29; Matt: "can we show the inbetween level
load screens" - the map's picture, its name and blurb, LOADING and its bar)

A map loads within one engine frame (idSessionLocal::ExecuteMapChange):
seconds that hold the host's thread. Doom 3 kept its loading GUI up through
them (guis/map/<map>.gui, its bar filled by the map_loading the pacifier
sets) by drawing it again at each pacifier update (UpdateScreen, every 100
ms), through the second ShowLoadingGui spins it, and as the bar runs to the
end. Each such draw is a command list of its own ending in a buffer swap: it
is collected here into a picture of its own, drawn there and then by the
workers - the engine waits for it, nothing else goes on - and handed to the
host (d3e_import_t.loading), which shows it before the engine goes on. At
most d3e_loadingRate times a second; the lists between are dropped.
*/
static guiSlot_t	loadingSlot;
static bool			loadingCollecting;
static int			loadingShown;		// Sys_Milliseconds the host was last given one

static void LoadingNewList( void ) {
	loadingCollecting = false;
	if ( !sessLocal.insideExecuteMapChange || guiClosed || !D3E_HostWantsLoading() ) {
		return;
	}
	const int rate = d3e_loadingRate.GetInteger();
	const int now = Sys_Milliseconds();
	if ( rate <= 0 || ( loadingShown && now - loadingShown >= 0 && now - loadingShown < 1000 / rate ) ) {
		return;
	}
	const int scale = idMath::ClampInt( 1, 4, d3e_screenScale.GetInteger() );
	if ( loadingSlot.rgba && loadingSlot.width != GUI_W * scale ) {
		Mem_Free( loadingSlot.rgba );
		Mem_Free( loadingSlot.back );
		loadingSlot.rgba = loadingSlot.back = NULL;
	}
	if ( !loadingSlot.rgba ) {
		loadingSlot.width = GUI_W * scale;
		loadingSlot.height = GUI_H * scale;
		loadingSlot.rgba = (byte *)Mem_ClearedAlloc( loadingSlot.width * loadingSlot.height * 4 );
		loadingSlot.back = (byte *)Mem_ClearedAlloc( loadingSlot.width * loadingSlot.height * 4 );
		loadingSlot.inUse = true;
		loadingSlot.entityIndex = -1;
		loadingSlot.model = "the loading screen";
		loadingSlot.materialName = "2D";
	}
	guiJob_t &job = loadingSlot.job;
	job.draws.clear();
	job.verts.clear();
	job.indexes.clear();
	job.numFrames = 0;
	loadingSlot.numSurfaces = 0;
	loadingCollecting = true;
}

// its list's buffer swap: drawn, waited for, and to the host
static void LoadingSwapped( void ) {
	if ( !loadingCollecting ) {
		return;
	}
	loadingCollecting = false;
	if ( !loadingSlot.numSurfaces || guiClosed ) {
		return;
	}
	StartWorkers();
	QueueJob( &loadingSlot, numWorkers, true );
	// (shutdown, the one thing that stops a worker for good, is this thread's)
	while ( loadingSlot.state.load() != SLOT_DONE ) {
		std::this_thread::yield();
	}
	byte *drawn = loadingSlot.back;
	loadingSlot.back = loadingSlot.rgba;
	loadingSlot.rgba = drawn;
	loadingSlot.serial++;
	loadingSlot.state.store( SLOT_IDLE );
	if ( d3e_guiStats.GetInteger() ) {
		common->Printf( "loading screen: %d surfaces, %d stages, %.2f ms (%d workers)\n", loadingSlot.numSurfaces,
						(int)loadingSlot.job.draws.size(), loadingSlot.drawMs, numWorkers );
	}
	loadingShown = Sys_Milliseconds();
	D3E_HostLoading( loadingSlot.rgba, loadingSlot.width, loadingSlot.height );
}

void D3E_ScreenNewList( void ) {
	ScreenDrop();
	LoadingNewList();
}

/*
A frame's buffer swap (RC_SWAP_BUFFERS, d3e_backend.cpp): its 2D is all
there, so its job goes to the workers now rather than at the next frame's
start - the picture can be done by then, and taken in that frame. Not while a
map loads: its frames are the loading screen's (LoadingSwapped); the screen's
own job still goes at the next frame's start, as before.
*/
void D3E_ScreenSwapped( void ) {
	if ( sessLocal.insideExecuteMapChange ) {
		LoadingSwapped();
		return;
	}
	if ( !screenCollecting ) {
		return;
	}
	screenCollecting = false;
	screenSlot.job.sceneFrame = D3E_SceneFrame();
	StartWorkers();
	QueueJob( &screenSlot, numWorkers, true );
}

/*
A copy of what was drawn into an image (RC_COPY_RENDER, d3e_backend.cpp). A
wipe's - idSessionLocal::StartWipe draws the screen as it is (the loading
screen, as a map comes up) and copies it to _scratch, to fade from - was
drawn for the copy, never onto the screen: dropped. Other copies stay:
berserk and double vision draw the view and HUD into a crop and copy it, then
draw the copy, which there is none of here - the HUD is the part of that the
screen can show.
*/
void D3E_ScreenCopied( void ) {
	const unsigned now = (unsigned)Sys_Milliseconds();
	if ( sessLocal.wipeStartTime < sessLocal.wipeStopTime && ( sessLocal.wipeHold || now < sessLocal.wipeStopTime ) ) {
		ScreenDrop();
	}
}

static idList<float> registers;		// a material's, evaluated (engine thread)

// a 2D view (no render world): its surfaces, in the order drawn, onto the
// screen's job - or, while a map loads, the loading screen's
static void CaptureInto( guiSlot_t &slot, const viewDef_t *view );
static void CaptureWorldInto( guiSlot_t &slot, const viewDef_t *view );

void D3E_CaptureScreen( const viewDef_t *view ) {
	if ( !view ) {
		return;
	}
	if ( view->renderWorld ) {
		// a GUI's own world, with no map: the main menu's Mars (THE GUI'S OWN
		// 3D VIEW, below), in its place between the 2D drawn before it and after
		if ( d3e_guiWorlds.GetBool() && !view->isSubview && !view->renderWorld->mapName.Length() &&
			 !sessLocal.insideExecuteMapChange && screenCollecting ) {
			CaptureWorldInto( screenSlot, view );
		}
		return;
	}
	if ( sessLocal.insideExecuteMapChange ) {
		if ( loadingCollecting ) {
			CaptureInto( loadingSlot, view );
		}
		return;
	}
	if ( screenCollecting ) {
		CaptureInto( screenSlot, view );
	}
}

static void CaptureInto( guiSlot_t &slot, const viewDef_t *view ) {
	guiJob_t &job = slot.job;
	for ( int i = 0; i < view->numDrawSurfs; i++ ) {
		const drawSurf_t *ds = view->drawSurfs[i];
		const srfTriangles_t *tri = ds ? ds->geo : NULL;
		if ( !tri || !tri->verts || !tri->indexes || tri->numIndexes < 3 || !ds->material ) {
			continue;
		}
		// its colour was the entity parms the registers were evaluated with
		// (idGuiModel::EmitSurface)
		guiModelSurface_t surf;
		surf.material = ds->material;
		for ( int c = 0; c < 4; c++ ) {
			surf.color[c] = ds->shaderRegisters ? ds->shaderRegisters[EXP_REG_PARM0 + c] : 1.0f;
		}
		surf.firstVert = (int)job.verts.size();
		surf.numVerts = tri->numVerts;
		surf.firstIndex = (int)job.indexes.size();
		surf.numIndexes = tri->numIndexes;
		job.verts.insert( job.verts.end(), tri->verts, tri->verts + tri->numVerts );
		job.indexes.insert( job.indexes.end(), tri->indexes, tri->indexes + tri->numIndexes );
		// Doom 3's 640 x 480 to the screen's pixels
		if ( slot.width != GUI_W ) {
			const float sx = slot.width / (float)GUI_W, sy = slot.height / (float)GUI_H;
			for ( size_t v = surf.firstVert; v < job.verts.size(); v++ ) {
				job.verts[v].xyz.x *= sx;
				job.verts[v].xyz.y *= sy;
			}
		}
		AddSurface( job, surf, view );
		slot.numSurfaces++;
	}
}

/*
===============================================================================

THE GUI'S OWN 3D VIEW (Q2RTX, 2026-12-02)

Matt: "the title screen in Doom doesn't look quite right. Right now you see
the doom logo and after a couple seconds the mars planet fades in. It should
start and the planet should zoom in." The planet is a renderDef in
guis/mainmenu.gui (MarsRender; ui/RenderWindow.cpp): a world of the GUI's own -
models/wipes/planet2.lwo (hst_mars, under a translucent dust shell that
scrolls) and one point light - rendered as a 3D view in the window's rect,
its camera moved by the GUI from 220 units off to 48 over 9.5 s (viewOffset)
while the planet turns in (modelRotate) and the light swings round
(lightOrigin). The screen took only 2D views, so none of it was drawn: what
faded in was MarsHighlight, the rim glow over where the planet should be (2D,
from 10.7 s).

Drawn here as Doom 3 drew it, onto the screen's job in its place between the
2D drawn before it (the stars, the window's dark backing) and after (the rim,
the logo, the buttons). Each vertex is lit as an interaction lit it: N.L
times the light's projected picture, its falloff and its colour (its shader's
stages, evaluated) times r_lightScale; the surface's diffuse stages are drawn
over that colour - an opaque material replacing what is under it, black
where unlit, as the depth fill painted it; a translucent one (the dust)
added, as its interactions were. Projected through the view's own camera, fov
and rect. Front faces only: a sphere's never overlap, so no depth buffer is
needed. Per vertex, not per pixel: the heightmap's relief is not in it.
d3e_guiWorlds 0 = left out, as before.

===============================================================================
*/

struct worldLight_t {
	idVec3				origin;
	idPlane				project[4];		// s, t, q, falloff (idRenderLightLocal::lightProject)
	const cpuImage_t *	falloff;
	int					numStages;
	const cpuImage_t *	image[4];
	float				color[4][3];
};

// a texel at s t (0 to 1, nearest) as 0 to 1; off the picture 0 (a light's edge)
static void WorldTexel( const cpuImage_t *im, float s, float t, float out[3] ) {
	if ( s < 0.0f || s > 1.0f || t < 0.0f || t > 1.0f ) {
		out[0] = out[1] = out[2] = 0.0f;
		return;
	}
	if ( !im ) {
		out[0] = out[1] = out[2] = 1.0f;
		return;
	}
	const int x = Min( im->width - 1, (int)( s * im->width ) );
	const int y = Min( im->height - 1, (int)( t * im->height ) );
	const byte *p = im->rgba + ( y * im->width + x ) * 4;
	for ( int c = 0; c < 3; c++ ) {
		out[c] = p[c] * ( 1.0f / 255.0f );
	}
}

static void CaptureWorldInto( guiSlot_t &slot, const viewDef_t *view ) {
	const renderView_t &rv = view->renderView;
	const idRenderWorldLocal *world = view->renderWorld;
	if ( rv.width <= 0 || rv.height <= 0 || rv.fov_x <= 0.0f || rv.fov_y <= 0.0f ) {
		return;
	}

	// its lights, as the back end would have had them
	static idList<worldLight_t> lights;
	lights.SetNum( 0, false );
	for ( int i = 0; i < world->lightDefs.Num(); i++ ) {
		const idRenderLightLocal *ld = world->lightDefs[i];
		if ( !ld || !ld->lightShader ) {
			continue;
		}
		worldLight_t wl;
		wl.origin = ld->globalLightOrigin;
		for ( int k = 0; k < 4; k++ ) {
			wl.project[k] = ld->lightProject[k];
		}
		wl.falloff = ld->falloffImage ? CpuImage( ld->falloffImage ) : NULL;
		const idMaterial *shader = ld->lightShader;
		registers.SetNum( Max( shader->GetNumRegisters(), 1 ), false );
		float *regs = registers.Ptr();
		shader->EvaluateRegisters( regs, ld->parms.shaderParms, view, ld->parms.referenceSound );
		wl.numStages = 0;
		for ( int s = 0; s < shader->GetNumStages() && wl.numStages < 4; s++ ) {
			const shaderStage_t *stage = shader->GetStage( s );
			if ( !regs[stage->conditionRegister] ) {
				continue;
			}
			wl.image[wl.numStages] = stage->texture.image ? CpuImage( stage->texture.image ) : NULL;
			for ( int c = 0; c < 3; c++ ) {
				wl.color[wl.numStages][c] = regs[stage->color.registers[c]];
			}
			wl.numStages++;
		}
		if ( wl.numStages ) {
			lights.Append( wl );
		}
	}

	const float tanX = tanf( DEG2RAD( rv.fov_x * 0.5f ) ), tanY = tanf( DEG2RAD( rv.fov_y * 0.5f ) );
	const float sx = slot.width / (float)GUI_W, sy = slot.height / (float)GUI_H;
	float lightScale = cvarSystem->GetCVarFloat( "r_lightScale" );
	if ( lightScale <= 0.0f ) {
		lightScale = 2.0f;
	}
	const idVec3 eye = rv.vieworg;
	guiJob_t &job = slot.job;
	static std::vector<idVec3> worldPos;
	static std::vector<char> behind;

	// the opaque surfaces, then the translucent ones over them, as its passes
	for ( int pass = 0; pass < 2; pass++ ) {
		for ( int i = 0; i < view->numDrawSurfs; i++ ) {
			const drawSurf_t *ds = view->drawSurfs[i];
			const srfTriangles_t *tri = ds ? ds->geo : NULL;
			const idMaterial *material = ds ? ds->material : NULL;
			if ( !tri || !tri->verts || !tri->indexes || tri->numIndexes < 3 || !material || !ds->space ) {
				continue;
			}
			const bool opaque = material->Coverage() != MC_TRANSLUCENT;
			if ( opaque != ( pass == 0 ) ) {
				continue;
			}
			const float *regs = ds->shaderRegisters;
			if ( !regs ) {
				float parms[MAX_ENTITY_SHADER_PARMS];
				const idRenderEntityLocal *def = ds->space->entityDef;
				for ( int p = 0; p < MAX_ENTITY_SHADER_PARMS; p++ ) {
					parms[p] = def ? def->parms.shaderParms[p] : 1.0f;
				}
				registers.SetNum( Max( material->GetNumRegisters(), 1 ), false );
				material->EvaluateRegisters( registers.Ptr(), parms, view, NULL );
				regs = registers.Ptr();
			}

			// the vertices, lit, onto the screen
			const int firstVert = (int)job.verts.size();
			worldPos.resize( tri->numVerts );
			behind.resize( tri->numVerts );
			for ( int v = 0; v < tri->numVerts; v++ ) {
				idVec3 P, N;
				R_LocalPointToGlobal( ds->space->modelMatrix, tri->verts[v].xyz, P );
				R_LocalVectorToGlobal( ds->space->modelMatrix, tri->verts[v].normal, N );
				N.Normalize();
				worldPos[v] = P;
				float lit[3] = { 0.0f, 0.0f, 0.0f };
				for ( int l = 0; l < lights.Num(); l++ ) {
					const worldLight_t &wl = lights[l];
					idVec3 L = wl.origin - P;
					L.Normalize();
					const float ndl = N * L;
					const float q = wl.project[2].Distance( P );
					if ( ndl <= 0.0f || q <= 0.0f ) {
						continue;
					}
					const float s = wl.project[0].Distance( P ) / q, t = wl.project[1].Distance( P ) / q;
					float fall[3] = { 1.0f, 1.0f, 1.0f };
					if ( wl.falloff ) {
						WorldTexel( wl.falloff, wl.project[3].Distance( P ), 0.5f, fall );
					}
					for ( int st = 0; st < wl.numStages; st++ ) {
						float tex[3];
						WorldTexel( wl.image[st], s, t, tex );
						for ( int c = 0; c < 3; c++ ) {
							lit[c] += ndl * tex[c] * fall[c] * wl.color[st][c];
						}
					}
				}
				const idVec3 d = P - eye;
				float fwd = d * rv.viewaxis[0];
				const float left = d * rv.viewaxis[1], up = d * rv.viewaxis[2];
				behind[v] = fwd < 0.1f;
				if ( fwd < 0.1f ) {
					fwd = 0.1f;
				}
				idDrawVert dv;
				dv.Clear();
				dv.xyz.x = ( rv.x + rv.width * 0.5f * ( 1.0f - left / ( fwd * tanX ) ) ) * sx;
				dv.xyz.y = ( rv.y + rv.height * 0.5f * ( 1.0f - up / ( fwd * tanY ) ) ) * sy;
				dv.st = tri->verts[v].st;
				for ( int c = 0; c < 3; c++ ) {
					dv.color[c] = (byte)idMath::ClampInt( 0, 255, idMath::FtoiFast( lit[c] * 255.0f ) );
				}
				dv.color[3] = 255;
				job.verts.push_back( dv );
			}

			// its front faces, none behind the eye (R_DeriveFacePlanes' normal)
			const int firstIndex = (int)job.indexes.size();
			for ( int k = 0; k + 2 < tri->numIndexes; k += 3 ) {
				const glIndex_t i1 = tri->indexes[k], i2 = tri->indexes[k + 1], i3 = tri->indexes[k + 2];
				if ( behind[i1] || behind[i2] || behind[i3] ) {
					continue;
				}
				const idVec3 d1 = worldPos[i2] - worldPos[i1], d2 = worldPos[i3] - worldPos[i1];
				if ( d2.Cross( d1 ) * ( eye - worldPos[i1] ) <= 0.0f ) {
					continue;
				}
				job.indexes.push_back( i1 );
				job.indexes.push_back( i2 );
				job.indexes.push_back( i3 );
			}
			const int numIndexes = (int)job.indexes.size() - firstIndex;
			if ( !numIndexes ) {
				job.verts.resize( firstVert );
				continue;
			}

			// its diffuse stages over the light: the first of an opaque one
			// replaces what is under it, the rest add
			bool first = opaque;
			int drawn = 0;
			for ( int s = 0; s < material->GetNumStages(); s++ ) {
				const shaderStage_t *stage = material->GetStage( s );
				if ( stage->lighting != SL_DIFFUSE || !regs[stage->conditionRegister] ) {
					continue;
				}
				stageDraw_t sd = {};
				sd.image = stage->texture.image ? *CpuImage( stage->texture.image ) : cpuImage_t{ 1, 1, whitePixel, true };
				for ( int c = 0; c < 3; c++ ) {
					sd.color[c] = regs[stage->color.registers[c]] * lightScale;
				}
				sd.color[3] = 1.0f;
				sd.vertexColor = SVC_MODULATE;
				sd.hasMatrix = stage->texture.hasMatrix;
				if ( sd.hasMatrix ) {
					for ( int r = 0; r < 2; r++ ) {
						for ( int c = 0; c < 3; c++ ) {
							sd.matrix[r][c] = regs[stage->texture.matrix[r][c]];
						}
					}
				}
				sd.srcBlend = GLS_SRCBLEND_ONE;
				sd.dstBlend = first ? GLS_DSTBLEND_ZERO : GLS_DSTBLEND_ONE;
				sd.blend = first ? BLEND_REPLACE : BLEND_ADD;
				for ( int c = 0; c < 4; c++ ) {
					sd.writeColor[c] = true;
				}
				sd.cull = CT_TWO_SIDED;		// culled above
				sd.name = material->GetName();
				sd.firstVert = firstVert;
				sd.firstIndex = firstIndex;
				sd.numIndexes = numIndexes;
				job.draws.push_back( sd );
				first = false;
				drawn++;
			}
			// an opaque one with nothing lit to show: black, as the depth fill
			if ( opaque && !drawn ) {
				stageDraw_t sd = {};
				sd.image = cpuImage_t{ 1, 1, blackPixel, true };
				sd.color[0] = sd.color[1] = sd.color[2] = sd.color[3] = 1.0f;
				sd.vertexColor = SVC_IGNORE;
				sd.srcBlend = GLS_SRCBLEND_ONE;
				sd.dstBlend = GLS_DSTBLEND_ZERO;
				sd.blend = BLEND_REPLACE;
				for ( int c = 0; c < 4; c++ ) {
					sd.writeColor[c] = true;
				}
				sd.cull = CT_TWO_SIDED;
				sd.name = material->GetName();
				sd.firstVert = firstVert;
				sd.firstIndex = firstIndex;
				sd.numIndexes = numIndexes;
				job.draws.push_back( sd );
			}
			slot.numSurfaces++;
		}
	}
}

void D3E_GetScreen( const unsigned char **rgba, int *width, int *height, int *serial, int *frame, int *covered ) {
	*rgba = screenSlot.rgba;
	*width = screenSlot.width;
	*height = screenSlot.height;
	*serial = screenSlot.serial;
	*frame = screenSlot.shownFrame;
	*covered = screenSlot.shownCovered;
}

void D3E_GetGuis( int *num, const d3e_gui_t **guis ) {
	*num = numExported;
	*guis = exported;
}

/*
A screen's slot: its entity's, of its material - and, on a model that does not
move its surfaces, at its middle, since the world's area models carry several
screens of one material, each placed in the map apart (doom3.c d3_gui_slot).
An animated model's surfaces move in its own space: the view weapon's ammo
display went up to a pale sheet and back with every shot of the plasma gun,
and while the machine gun reloaded (Matt, 11-28) - the fire and reload
animations moved its middle past half a unit, so each frame took a new slot,
cleared, its picture not drawn yet, and with the slots used up none at all.
Its entity has one GUI per material (gui, gui2, gui3), as the host takes it, so
there (byEntity) the middle only follows.
*/
static guiSlot_t *FindSlot( int entityIndex, const idMaterial *material, const idVec3 &localCenter, bool byEntity ) {
	guiSlot_t *unused = NULL, *oldest = NULL;
	for ( int i = 0; i < MAX_GUI_SLOTS; i++ ) {
		guiSlot_t *s = &slots[i];
		if ( !s->inUse ) {
			if ( !unused ) {
				unused = s;
			}
			continue;
		}
		if ( s->entityIndex == entityIndex && s->material == material &&
			 ( byEntity || ( s->localCenter - localCenter ).LengthSqr() < 0.25f ) ) {
			s->localCenter = localCenter;
			return s;
		}
		// one not seen this frame, and not being drawn, may be taken over
		if ( s->lastFrame != guiFrame && s->state.load() == SLOT_IDLE &&
			 ( !oldest || s->lastFrame < oldest->lastFrame ) ) {
			oldest = s;
		}
	}
	guiSlot_t *s = unused ? unused : oldest;
	if ( !s ) {
		return NULL;
	}
	s->inUse = true;
	s->entityIndex = entityIndex;
	s->material = material;
	s->localCenter = localCenter;
	s->serial++;
	s->lastDrawn = 0;
	s->lastFrame = 0;
	if ( !s->rgba ) {
		s->width = GUI_W;
		s->height = GUI_H;
		s->rgba = (byte *)Mem_Alloc( GUI_W * GUI_H * 4 );
		s->back = (byte *)Mem_Alloc( GUI_W * GUI_H * 4 );
	}
	memset( s->rgba, 0, GUI_W * GUI_H * 4 );
	return s;
}

// a render target's image (_currentRender, _scratch...): a copy of what GL
// drew, which there is none of - an effect over the screen that would come
// out a white sheet (CpuImage)
static bool RenderTargetImage( const idImage *image ) {
	const char *name = image->imgName.c_str();
	return !idStr::Icmpn( name, "_current", 8 ) || !idStr::Icmpn( name, "_scratch", 8 ) ||
		   !idStr::Icmpn( name, "_accum", 6 );
}

// one run of the GUI model: its material's stages that draw, onto the job
static void AddSurface( guiJob_t &job, const guiModelSurface_t &surf, const viewDef_t *view ) {
	const idMaterial *material = surf.material;
	if ( !material || surf.numIndexes < 3 ) {
		return;
	}
	float parms[MAX_ENTITY_SHADER_PARMS];
	memset( parms, 0, sizeof( parms ) );
	for ( int c = 0; c < 4; c++ ) {
		parms[c] = surf.color[c];
	}
	registers.SetNum( Max( material->GetNumRegisters(), 1 ), false );
	float *regs = registers.Ptr();
	material->EvaluateRegisters( regs, parms, view, NULL );

	for ( int i = 0; i < material->GetNumStages(); i++ ) {
		const shaderStage_t *stage = material->GetStage( i );
		if ( !regs[stage->conditionRegister] ) {
			continue;
		}
		if ( stage->lighting != SL_AMBIENT || stage->newStage ) {
			continue;
		}

		stageDraw_t sd;
		for ( int c = 0; c < 4; c++ ) {
			sd.color[c] = regs[stage->color.registers[c]];
		}
		sd.srcBlend = stage->drawStateBits & GLS_SRCBLEND_BITS;
		sd.dstBlend = stage->drawStateBits & GLS_DSTBLEND_BITS;
		// what GL skipped (tr_render.cpp): nothing it would change, an add of
		// black, a blend at alpha 0
		if ( sd.srcBlend == GLS_SRCBLEND_ZERO && sd.dstBlend == GLS_DSTBLEND_ONE ) {
			continue;
		}
		if ( sd.srcBlend == GLS_SRCBLEND_ONE && sd.dstBlend == GLS_DSTBLEND_ONE &&
			 sd.color[0] <= 0 && sd.color[1] <= 0 && sd.color[2] <= 0 ) {
			continue;
		}
		if ( sd.srcBlend == GLS_SRCBLEND_SRC_ALPHA && sd.dstBlend == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA &&
			 sd.color[3] <= 0 ) {
			continue;
		}
		sd.writeColor[0] = !( stage->drawStateBits & GLS_REDMASK );
		sd.writeColor[1] = !( stage->drawStateBits & GLS_GREENMASK );
		sd.writeColor[2] = !( stage->drawStateBits & GLS_BLUEMASK );
		sd.writeColor[3] = !( stage->drawStateBits & GLS_ALPHAMASK );
		const bool allColor = sd.writeColor[0] && sd.writeColor[1] && sd.writeColor[2] && sd.writeColor[3];
		if ( !allColor ) {
			sd.blend = BLEND_OTHER;
		} else if ( sd.srcBlend == GLS_SRCBLEND_ONE && sd.dstBlend == GLS_DSTBLEND_ZERO ) {
			sd.blend = BLEND_REPLACE;
		} else if ( sd.srcBlend == GLS_SRCBLEND_SRC_ALPHA && sd.dstBlend == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA ) {
			sd.blend = BLEND_ALPHA;
		} else if ( sd.srcBlend == GLS_SRCBLEND_ONE && sd.dstBlend == GLS_DSTBLEND_ONE ) {
			sd.blend = BLEND_ADD;
		} else {
			sd.blend = BLEND_OTHER;
		}
		sd.cull = material->GetCullType();
		sd.vertexColor = stage->vertexColor;
		sd.alphaTest = stage->hasAlphaTest;
		sd.alphaRef = stage->hasAlphaTest ? regs[stage->alphaTestRegister] : 0.0f;
		sd.hasMatrix = stage->texture.hasMatrix;
		if ( sd.hasMatrix ) {
			for ( int r = 0; r < 2; r++ ) {
				for ( int c = 0; c < 3; c++ ) {
					sd.matrix[r][c] = regs[stage->texture.matrix[r][c]];
				}
			}
		}

		// the stage's image: a video's frame for the view's time (copied: the
		// next one is decoded into the same memory), or a picture
		if ( stage->texture.cinematic ) {
			const int ms = (int)( 1000 * ( view->floatTime + view->renderView.shaderParms[11] ) );
			cinData_t cin = stage->texture.cinematic->ImageForTime( ms );
			if ( cin.image && cin.imageWidth > 0 && cin.imageHeight > 0 ) {
				if ( job.numFrames == (int)job.frames.size() ) {
					job.frames.emplace_back();
				}
				std::vector<byte> &frame = job.frames[job.numFrames++];
				frame.assign( cin.image, cin.image + cin.imageWidth * cin.imageHeight * 4 );
				sd.image.width = cin.imageWidth;
				sd.image.height = cin.imageHeight;
				sd.image.rgba = frame.data();
				sd.image.clamp = false;
			} else {
				sd.image.width = sd.image.height = 1;
				sd.image.rgba = blackPixel;
				sd.image.clamp = true;
			}
		} else if ( stage->texture.image ) {
			if ( RenderTargetImage( stage->texture.image ) ) {
				continue;
			}
			sd.image = *CpuImage( stage->texture.image );
		} else {
			sd.image.width = sd.image.height = 1;
			sd.image.rgba = whitePixel;
			sd.image.clamp = true;
		}

		sd.pixels = 0;
		sd.name = material->GetName();
		sd.firstVert = surf.firstVert;
		sd.firstIndex = surf.firstIndex;
		sd.numIndexes = surf.numIndexes;
		job.draws.push_back( sd );
	}
}

void D3E_CaptureGui( const drawSurf_t *drawSurf, idGuiModel *model ) {
	if ( !drawSurf || !drawSurf->geo || !drawSurf->space || !model || !tr.viewDef ) {
		return;
	}
	const idRenderEntityLocal *def = drawSurf->space->entityDef;
	const idVec3 localCenter = drawSurf->geo->bounds.GetCenter();
	const bool animated = def && def->parms.hModel && def->parms.hModel->IsDynamicModel() != DM_STATIC;
	guiSlot_t *s = FindSlot( def ? def->index : -1, drawSurf->material, localCenter, animated );
	if ( !s || s->lastFrame == guiFrame ) {
		return;			// none free, or drawn already this frame (a second view of it)
	}
	s->lastFrame = guiFrame;
	s->model = ( def && def->parms.hModel ) ? def->parms.hModel->Name() : "";
	s->materialName = drawSurf->material ? drawSurf->material->GetName() : "";
	s->origin = def ? def->parms.origin : vec3_origin;
	R_LocalPointToGlobal( drawSurf->space->modelMatrix, localCenter, s->center );

	// a new picture, if its last one is done and it is time
	const int now = Sys_Milliseconds();
	const int rate = d3e_guiRate.GetInteger();
	if ( s->state.load() == SLOT_IDLE && ( !s->lastDrawn || rate <= 0 || now - s->lastDrawn >= 1000 / rate ) ) {
		StartWorkers();
		s->lastDrawn = now;
		const d3eGuiModelLists *lists = reinterpret_cast<const d3eGuiModelLists *>( model );
		guiJob_t &job = s->job;
		job.draws.clear();
		job.numFrames = 0;
		for ( int i = 0; i < lists->surfaces.Num(); i++ ) {
			AddSurface( job, lists->surfaces[i], tr.viewDef );
		}
		s->numSurfaces = lists->surfaces.Num();
		job.verts.assign( lists->verts.Ptr(), lists->verts.Ptr() + lists->verts.Num() );
		job.indexes.assign( lists->indexes.Ptr(), lists->indexes.Ptr() + lists->indexes.Num() );
		QueueJob( s, d3e_guiBands.GetInteger() > 0 ? d3e_guiBands.GetInteger() : Max( 1, numWorkers ), false );
	}

	if ( numExported < MAX_GUI_SLOTS ) {
		d3e_gui_t &g = exported[numExported++];
		g.model = s->model.c_str();
		g.material = s->materialName.c_str();
		g.entity_index = s->entityIndex;
		for ( int c = 0; c < 3; c++ ) {
			g.origin[c] = s->origin[c];
			g.center[c] = s->center[c];
			g.local_center[c] = s->localCenter[c];
		}
		g.width = s->width;
		g.height = s->height;
		g.rgba = s->rgba;
		g.serial = s->serial;
	}
}
