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
THE NULL GL (Q2RTX, 2026-11-27)

Inside Q2RTX the path tracer draws Doom 3, so the engine's OpenGL back end
must run without drawing anything - while its FRONT END (portal culling,
md5 skinning, deforms, particles, GUI surfaces) runs for real, because that
is what the host takes each frame.

dhewm3's sys/stub/stub_gl.cpp already has every GL 1.1 function as a stub,
and GLimp_Init/SwapBuffers that make no window. But its
GLimp_ExtensionPointer hands back one empty function for every name, and the
renderer fetches ALL its GL functions through it (renderer/qgl_proc.h) - so
glGetString came back as garbage, every required extension read as missing
and init refused: "the current video card / driver combination does not
support the necessary features" (11-27).

So stub_gl.cpp is built with its GLimp_ExtensionPointer renamed away
(d3engine_targets.cmake) and this one answers instead: a GL 1.1 name gets
the stub's own function (the stub's glGetString lists the four extensions
the renderer must have), and anything else - an extension function - one
that returns 0, which x64 calls may take with any arguments.
*/

#include "sys/platform.h"

#include "renderer/tr_local.h"

#ifdef _MSC_VER
// the GL headers declare the stub's functions dllimport; they are this DLL's own
#pragma warning( disable : 4273 )
#endif

typedef struct {
	const char		*name;
	GLExtension_t	function;
} nullGLFunction_t;

#define QGLPROC( name, rettype, args ) { #name, (GLExtension_t)name },
static const nullGLFunction_t nullGLFunctions[] = {
#include "renderer/qgl_proc.h"
};
#undef QGLPROC

static intptr_t NullGL_Zero( void ) {
	return 0;
}

/*
Two answers of our own (11-27, second try):

- The extension list adds ARB_vertex_buffer_object. Without it the vertex
  cache takes its "virtual memory" path, which reads the vbo of a header the
  block allocator never cleared, finds garbage there and calls
  qglBindBufferARB - NULL, since the extension's functions were never fetched.
  With it every buffer call is a no-op here and no copy of the geometry is
  kept: the host draws from the triangles themselves, not the cache.
- glGenBuffersARB and glGenTextures hand out real, distinct names, so nothing
  mistakes one for "none". The stub's glGenTextures wrote nothing, so an image
  stayed TEXTURE_NOT_LOADED after its upload, and its Bind loaded it again:
  R_DefaultImage -> GenerateImage -> Bind -> ActuallyLoadImage -> R_DefaultImage
  until the stack ran out (11-27).
- ARB_vertex_program and ARB_fragment_program: dhewm3 has only the ARB2 back
  end and refuses to start without it ("SetbackEndRenderer: bad back end").
  Its program loads then ask GL_PROGRAM_ERROR_POSITION_ARB, which is -1 for
  "no error".
*/
static const GLubyte * APIENTRY NullGL_GetString( GLenum name ) {
	switch ( name ) {
	case GL_EXTENSIONS:
		return (const GLubyte *)"GL_ARB_multitexture GL_ARB_texture_env_combine GL_ARB_texture_cube_map "
			"GL_ARB_texture_env_dot3 GL_ARB_vertex_buffer_object GL_ARB_vertex_program GL_ARB_fragment_program";
	case GL_VENDOR:
		return (const GLubyte *)"Q2RTX";
	case GL_RENDERER:
		return (const GLubyte *)"null GL (Q2RTX path tracer draws)";
	case GL_VERSION:
		return (const GLubyte *)"1.4";
	}
	return (const GLubyte *)"";
}

static void APIENTRY NullGL_GetIntegerv( GLenum pname, GLint *params ) {
	switch ( pname ) {
	case GL_PROGRAM_ERROR_POSITION_ARB:	*params = -1; break;
	case GL_MAX_TEXTURE_SIZE:			*params = 4096; break;
	case GL_MAX_TEXTURE_UNITS_ARB:		*params = 8; break;
	case GL_MAX_TEXTURE_COORDS_ARB:		*params = 8; break;
	case GL_MAX_TEXTURE_IMAGE_UNITS_ARB:	*params = 16; break;
	default:							*params = 0; break;
	}
}

static GLuint nullGLBufferNames;

static void APIENTRY NullGL_GenBuffers( GLsizei n, GLuint *buffers ) {
	for ( GLsizei i = 0; i < n; i++ ) {
		buffers[i] = ++nullGLBufferNames;
	}
}

/*
THE FRAME'S OWN VERTICES (11-28, API 14). A deformed surface - a muzzle
flash's sprite, the plasma gun's canister flames (d3e_scene.cpp
CaptureDeforms) - keeps its turned vertices nowhere but the vertex cache's
frame memory: R_FinishDeform copies them there and leaves the surface's verts
NULL. With every buffer call a no-op, that copy was lost. So the cache's
stream buffers - its frame-temp ones, the only buffers it gives
GL_STREAM_DRAW_ARB (VertexCache.cpp Init, allocatingTempBuffer) - are kept in
memory here, written as the cache writes them, and D3E_NullGLStream reads
them back. Static geometry is still not kept.
*/
#define NULLGL_MAX_STREAMS	16

static struct {
	GLuint		name;		// 0: free
	byte		*data;
	size_t		size;
} nullGLStreams[NULLGL_MAX_STREAMS];
static GLuint nullGLArrayBuffer;

static int NullGL_FindStream( GLuint name ) {
	for ( int i = 0; name && i < NULLGL_MAX_STREAMS; i++ ) {
		if ( nullGLStreams[i].name == name ) {
			return i;
		}
	}
	return -1;
}

static void APIENTRY NullGL_BindBuffer( GLenum target, GLuint buffer ) {
	if ( target == GL_ARRAY_BUFFER_ARB ) {
		nullGLArrayBuffer = buffer;
	}
}

static void APIENTRY NullGL_BufferData( GLenum target, GLsizeiptrARB size, const GLvoid *data, GLenum usage ) {
	if ( target != GL_ARRAY_BUFFER_ARB || !nullGLArrayBuffer ) {
		return;
	}
	int i = NullGL_FindStream( nullGLArrayBuffer );
	if ( usage != GL_STREAM_DRAW_ARB || size <= 0 ) {
		// given up, or made into a buffer of another kind
		if ( i >= 0 ) {
			Mem_Free( nullGLStreams[i].data );
			memset( &nullGLStreams[i], 0, sizeof( nullGLStreams[i] ) );
		}
		return;
	}
	if ( i < 0 ) {
		for ( int k = 0; k < NULLGL_MAX_STREAMS && i < 0; k++ ) {
			if ( !nullGLStreams[k].name ) {
				i = k;
			}
		}
		if ( i < 0 ) {
			return;
		}
	}
	if ( nullGLStreams[i].size != (size_t)size ) {
		Mem_Free( nullGLStreams[i].data );
		nullGLStreams[i].data = (byte *)Mem_ClearedAlloc( (int)size );
		nullGLStreams[i].size = nullGLStreams[i].data ? (size_t)size : 0;
	}
	nullGLStreams[i].name = nullGLStreams[i].data ? nullGLArrayBuffer : 0;
	if ( data && nullGLStreams[i].data ) {
		memcpy( nullGLStreams[i].data, data, (size_t)size );
	}
}

static void APIENTRY NullGL_BufferSubData( GLenum target, GLintptrARB offset, GLsizeiptrARB size, const GLvoid *data ) {
	if ( target != GL_ARRAY_BUFFER_ARB || !data || offset < 0 || size <= 0 ) {
		return;
	}
	const int i = NullGL_FindStream( nullGLArrayBuffer );
	if ( i < 0 || (size_t)offset + (size_t)size > nullGLStreams[i].size ) {
		return;
	}
	memcpy( nullGLStreams[i].data + offset, data, (size_t)size );
}

// a stream buffer's memory (THE FRAME'S OWN VERTICES), NULL if it is not one
const byte *D3E_NullGLStream( GLuint name, size_t *size ) {
	const int i = NullGL_FindStream( name );
	if ( i < 0 ) {
		*size = 0;
		return NULL;
	}
	*size = nullGLStreams[i].size;
	return nullGLStreams[i].data;
}

static GLuint nullGLTextureNames;

static void APIENTRY NullGL_GenTextures( GLsizei n, GLuint *textures ) {
	for ( GLsizei i = 0; i < n; i++ ) {
		textures[i] = ++nullGLTextureNames;
	}
}

GLExtension_t GLimp_ExtensionPointer( const char *name ) {
	if ( !strcmp( name, "glGenTextures" ) ) {
		return (GLExtension_t)NullGL_GenTextures;
	}
	if ( !strcmp( name, "glGetString" ) ) {
		return (GLExtension_t)NullGL_GetString;
	}
	if ( !strcmp( name, "glGetIntegerv" ) ) {
		return (GLExtension_t)NullGL_GetIntegerv;
	}
	if ( !strcmp( name, "glGenBuffersARB" ) || !strcmp( name, "glGenBuffers" ) ) {
		return (GLExtension_t)NullGL_GenBuffers;
	}
	if ( !strcmp( name, "glBindBufferARB" ) ) {
		return (GLExtension_t)NullGL_BindBuffer;
	}
	if ( !strcmp( name, "glBufferDataARB" ) ) {
		return (GLExtension_t)NullGL_BufferData;
	}
	if ( !strcmp( name, "glBufferSubDataARB" ) ) {
		return (GLExtension_t)NullGL_BufferSubData;
	}
	for ( int i = 0; i < (int)( sizeof( nullGLFunctions ) / sizeof( nullGLFunctions[0] ) ); i++ ) {
		if ( !strcmp( nullGLFunctions[i].name, name ) ) {
			return nullGLFunctions[i].function;
		}
	}
	return (GLExtension_t)NullGL_Zero;
}
