/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2003-2006 Andrey Nazarov
Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.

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

#ifndef IMAGES_H
#define IMAGES_H

//
// images.h -- common image manager
//

#include "shared/list.h"
#include "common/files.h"
#include "common/zone.h"
#include "common/error.h"
#include "refresh/refresh.h"

#define R_Malloc(size)      Z_TagMalloc(size, TAG_RENDERER)
#define R_Mallocz(size)     Z_TagMallocz(size, TAG_RENDERER)

#if USE_REF == REF_GL
#define IMG_AllocPixels(x)  FS_AllocTempMem(x)
#define IMG_FreePixels(x)   FS_FreeTempMem(x)
#else
#define IMG_AllocPixels(x)  R_Malloc(x)
#define IMG_FreePixels(x)   Z_Free(x)
#endif

#define LUMINANCE(r, g, b) ((r) * 0.2126f + (g) * 0.7152f + (b) * 0.0722f)

#define U32_ALPHA   MakeColor(  0,   0,   0, 255)
#define U32_RGB     MakeColor(255, 255, 255,   0)

// absolute limit for OpenGL renderer
#define MAX_TEXTURE_SIZE            2048

typedef enum {
    IM_PCX,
    IM_WAL,
    IM_TGA,
    IM_JPG,
    IM_PNG,
    IM_MAX
} imageformat_t;

// Format of data in image_t.pix_data
typedef enum
{
    PF_R8G8B8A8_UNORM = 0,
    PF_R16_UNORM
} pixelformat_t;

typedef struct image_s {
    list_t          entry;
    char            name[MAX_IMAGE_PATH]; // game path (refresh.h)
    int             baselen; // without extension
    imagetype_t     type;
    imageflags_t    flags;
    int             width, height; // source image
    int             upload_width, upload_height; // after power of two and picmip
    int             registration_sequence; // 0 = free
	char            filepath[MAX_IMAGE_PATH]; // actual path loaded, with correct format extension
	int             is_srgb;
	uint64_t        last_modified;
	// a Quake 1 map's own texture (images.c load_q1_texture): a hash of the map's
	// pixels it was made from; 0 for every other image. Its name alone does not
	// say which picture it is (images.c Q1 TEXTURES SHARE NAMES).
	uint32_t        q1_source_hash;
#if REF_GL
    unsigned        texnum; // gl texture binding
    float           sl, sh, tl, th;
#endif
#if REF_VKPT
    byte            *pix_data; // todo: add miplevels
    pixelformat_t   pixel_format; // pixel format (only supported by VKPT renderer)
    vec3_t          light_color; // use this color if this is a light source
	vec2_t          min_light_texcoord;
	vec2_t          max_light_texcoord;
	bool            entire_texture_emissive;
	bool            processing_complete;
	// set once an alpha-masked emissive map has been folded into its RGB;
	// guards against multiplying twice on re-registration
	bool            emissive_alpha_folded;
	// a Quake III alpha-test mask (vkpt_alpha_mask_texture) with no pixel that
	// passes: Quake III never drew the surface
	bool            alpha_mask_empty;
	// The GPU texture is this many times pix_data's size, every texel a block of
	// N x N (nearest-neighbour upscaling); 0 or 1 = as loaded. pix_data - what
	// the materials, the light extraction and `mat author` read and paint - stays
	// as loaded. Set from the materials' rough_scale / metal_scale /
	// emissive_scale (material.c MAT_SyncUploadScales): texture filtering then
	// blends only a thin edge between texels instead of across whole ones, so a
	// low-resolution map keeps its texels crisp up close (Matt, 2026-11-25).
	// vkpt_image_upload_scale (texture_mips.h) is what is actually used.
	uint8_t         upload_scale;
#else
    byte            *pixels[4]; // mip levels
#endif
#if REF_SOFT
    // Software renderer: every mip level twice, as RGBA (32-bit mode) and as
    // palette indices (8-bit mode). Walls have 4 levels, everything else 1.
    byte            *sw_pixels[4];
    byte            *sw_pixels8[4];
    // Glow map (sw_glowmaps), 32-bit mode only. A wall's is one byte a texel
    // at its size and mips, how far each texel is taken to full light; a
    // skin's is RGBA, premultiplied, added after lighting.
    byte            *sw_glow[4];
    // A wall with holes (alpha under half): mip 0 again as palette indices,
    // the holes 255, for the 8-bit cache of an alpha tested face; sw_pixels8
    // keeps the filled texels every other face shows. NULL without holes.
    byte            *sw_holes8;
#endif
} image_t;

#define MAX_RIMAGES     8192

extern image_t  r_images[MAX_RIMAGES];
extern int      r_numImages;

extern int registration_sequence;

#define R_NOTEXTURE &r_images[0]

extern uint32_t d_8to24table[256];

// these are implemented in src/refresh/images.c
void IMG_ReloadAll(void);
image_t *IMG_Find(const char *name, imagetype_t type, imageflags_t flags);
// exactly this file, not an image of the same name from another format (foo.jpg for foo.png)
image_t *IMG_FindFile(const char *name, imagetype_t type, imageflags_t flags);
image_t *IMG_FindExisting(const char *name, imagetype_t type);
image_t *IMG_Clone(image_t *image, const char* new_name);
void IMG_FreeUnused(void);
void IMG_FreeAll(void);
void IMG_Init(void);
void IMG_Shutdown(void);
void IMG_GetPalette(void);
int IMG_LoadColormap(byte *pixels);
byte *IMG_LoadGlowMap(const image_t *image, int *width, int *height, bool *from_light);
// Doom 3 roughness (images.c d3rough): its cvar, and remaking every live one
cvar_t *IMG_D3RoughnessCvar(void);
int IMG_RemakeD3Rough(void (*edited)(image_t *image));

image_t *IMG_ForHandle(qhandle_t h);

int IMG_GetDimensions(const char* name, int* width, int* height);

void IMG_ResampleTexture(const byte *in, int inwidth, int inheight,
                         byte *out, int outwidth, int outheight);
void IMG_MipMap(byte *out, byte *in, int width, int height);

// these are implemented in src/refresh/[gl,sw]/images.c
extern void (*IMG_Unload)(image_t *image);
extern void (*IMG_Load)(image_t *image, byte *pic);
extern byte* (*IMG_ReadPixels)(int *width, int *height, int *rowbytes);
extern float* (*IMG_ReadPixelsHDR)(int *width, int *height);
// IMG_ReadPixels can read an HDR frame too, tone mapped to SDR (D3D12's divides by
// the UI's white), so PNG/JPG/TGA screenshots work in HDR mode. Every renderer's
// R_RegisterFunctions sets it.
extern bool IMG_ReadPixelsTakesHDR;

// The 3D view alone, without the 2D over it (client/doom3.c: the pictures Doom
// 3 wants of views - objective camera shots, savegame previews). R_GrabView
// asks for the next frame's 3D as it reaches the screen; IMG_ReadGrabbedView,
// after that frame is drawn, hands it over as IMG_ReadPixels does (RGB, bottom
// row first, sRGB values; an HDR screen tone mapped to SDR) or NULL while no
// frame's 3D has been grabbed. Both NULL where the renderer cannot (only vkpt
// can so far).
extern void (*R_GrabView)(void);
extern byte* (*IMG_ReadGrabbedView)(int *width, int *height, int *rowbytes);

// A map's thumbnail (client/levelshot.c): the last frame drawn, read back, its
// middle 4:3 cut out and shrunk to width x height (averaged in linear light),
// encoded as a JPEG into *data (Z_Malloc'd, the caller Z_Frees it). *brightness
// is the picture's mean luma, 0..255.
int IMG_GrabLevelshot(int width, int height, int quality, void **data, size_t *len, float *brightness);

#endif // IMAGES_H

/* vim: set ts=8 sw=4 tw=0 et : */
