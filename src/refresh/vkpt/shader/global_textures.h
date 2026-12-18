/*
Copyright (C) 2018 Christoph Schied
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

#ifndef  _TEXTURES_H_
#define  _TEXTURES_H_

#include "constants.h"

#define IMG_WIDTH  (qvk.extent_screen_images.width)
#define IMG_HEIGHT (qvk.extent_screen_images.height)
#define IMG_WIDTH_MGPU (qvk.extent_screen_images.width / qvk.device_count)
#define IMG_WIDTH_UNSCALED  (qvk.extent_unscaled.width)
#define IMG_HEIGHT_UNSCALED (qvk.extent_unscaled.height)

#define IMG_WIDTH_GRAD  ((qvk.extent_screen_images.width + GRAD_DWN - 1) / GRAD_DWN)
#define IMG_HEIGHT_GRAD ((qvk.extent_screen_images.height + GRAD_DWN - 1) / GRAD_DWN)
#define IMG_WIDTH_GRAD_MGPU  ((qvk.extent_screen_images.width + GRAD_DWN - 1) / GRAD_DWN / qvk.device_count)

#define IMG_WIDTH_TAA  (qvk.extent_taa_images.width)
#define IMG_HEIGHT_TAA  (qvk.extent_taa_images.height)

/* Big enough for whichever image the post-effect chain is working on. Without
   DLSS that is TAA_OUTPUT, sized IMG_WIDTH_TAA; with it, DLSS_OUTPUT, sized
   IMG_WIDTH_UNSCALED - and with DLSS on, extent_taa_images is the RENDER
   extent, so neither one dominates the other. One image at the max of the two
   serves both paths and is allocated once. */
#define IMG_WIDTH_POSTFX  (max(qvk.extent_taa_images.width,  qvk.extent_unscaled.width))
#define IMG_HEIGHT_POSTFX (max(qvk.extent_taa_images.height, qvk.extent_unscaled.height))

/* These are images that are to be used as render targets and buffers, but not textures. */
#define LIST_IMAGES \
	IMG_DO(PT_MOTION,                  0, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_TRANSPARENT,             1, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_COLOR_HF,        2, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_ATROUS_PING_LF_SH,    3, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(ASVGF_ATROUS_PONG_LF_SH,    4, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(ASVGF_ATROUS_PING_LF_COCG,  5, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(ASVGF_ATROUS_PONG_LF_COCG,  6, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(ASVGF_ATROUS_PING_HF,       7, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_ATROUS_PONG_HF,       8, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_ATROUS_PING_SPEC,     9, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_ATROUS_PONG_SPEC,    10, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_ATROUS_PING_MOMENTS, 11, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_ATROUS_PONG_MOMENTS, 12, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_COLOR,               13, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(ASVGF_GRAD_LF_PING,        14, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(ASVGF_GRAD_LF_PONG,        15, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(ASVGF_GRAD_HF_SPEC_PING,   16, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(ASVGF_GRAD_HF_SPEC_PONG,   17, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(PT_SHADING_POSITION,       18, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(FLAT_COLOR,                19, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(FLAT_MOTION,               20, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_GODRAYS_THROUGHPUT_DIST, 21, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(BLOOM_HBLUR,               22, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA / 4,   IMG_HEIGHT_TAA / 4 ) \
	IMG_DO(BLOOM_VBLUR,               23, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA / 4,   IMG_HEIGHT_TAA / 4 ) \
	IMG_DO(TAA_OUTPUT,                24, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(PT_VIEW_DIRECTION,         25, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_VIEW_DIRECTION2,        26, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_THROUGHPUT,             27, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_BOUNCE_THROUGHPUT,      28, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(HQ_COLOR_INTERLEAVED,      29, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_COLOR_LF_SH,            30, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_COLOR_LF_COCG,          31, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_COLOR_HF,               32, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_COLOR_SPEC,             33, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_GEO_NORMAL2,            34, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_REFLECT_MOTION,         35, R32G32_SFLOAT,       rg32f,   IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(DLSS_OUTPUT,               36, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_UNSCALED,  IMG_HEIGHT_UNSCALED) \
	IMG_DO(PT_VIEW_DEPTH_SPLIT,       37, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_RAY_LENGTH,             38, R32G32_SFLOAT,       rg32f,   IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_DLSS_MOTION,            39, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA)  \
	IMG_DO(DLSS_DEPTH,                40, R32_SFLOAT,          r32f,    IMG_WIDTH_TAA,       IMG_HEIGHT_TAA )  \
	IMG_DO(DLSS_REFLECT_MOTION,       41, R32G32_SFLOAT,       rg32f,   IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(PT_ALBEDO,                 42, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(DLSS_ALBEDO,               43, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,		 IMG_HEIGHT_TAA	) \
	IMG_DO(PT_ROUGHNESS,              44, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(DLSS_ROUGHNESS,            45, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,		 IMG_HEIGHT_TAA ) \
	IMG_DO(PT_NORMAL,                 46, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(DLSS_NORMAL,               47, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,		 IMG_HEIGHT_TAA ) \
	IMG_DO(PT_SPECULAR_ALBEDO,        48, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(DLSS_SPECULAR_ALBEDO,      49, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(PT_BEFORE_TRANSPARENT,     50, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(DLSS_BEFORE_TRANSPARENT,   51, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(PT_RAYLENGTH_DIFFUSE,      52, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(DLSS_RAYLENGTH_DIFFUSE,    53, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(PT_RAYLENGTH_SPECULAR,     54, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(DLSS_RAYLENGTH_SPECULAR,   55, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(PT_REFLECTED_ALBEDO,       56, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(DLSS_REFLECTED_ALBEDO,     57, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(DLSS_BLOOM_HBLUR,          58, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_UNSCALED / 4,   IMG_HEIGHT_UNSCALED / 4 ) \
	IMG_DO(DLSS_BLOOM_VBLUR,          59, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_UNSCALED / 4,   IMG_HEIGHT_UNSCALED / 4 ) \
	IMG_DO(DLSS_FG_OUTPUT,            60, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_UNSCALED,  IMG_HEIGHT_UNSCALED) \
	IMG_DO(DLSS_FG_OUTPUT2,           61, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_UNSCALED,  IMG_HEIGHT_UNSCALED) \
	IMG_DO(DLSS_FG_OUTPUT3,           62, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_UNSCALED,  IMG_HEIGHT_UNSCALED) \
	IMG_DO(DLSS_FG_OUTPUT4,           63, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_UNSCALED,  IMG_HEIGHT_UNSCALED) \
	IMG_DO(DLSS_FG_OUTPUT5,           64, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_UNSCALED,  IMG_HEIGHT_UNSCALED) \
	IMG_DO(DLSS_FG_DEPTH,             65, R32_SFLOAT,          r32f,    IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(PT_PRIMARY_DIST,           66, R16_SFLOAT,          r32f,    IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(MOTION_BLUR,               67, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_POSTFX,    IMG_HEIGHT_POSTFX) \
	IMG_DO(DLSS_RESPONSIVITY,         68, R16_SFLOAT,          r32f,    IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(DLSS5_MASK,                69, R8G8B8A8_UNORM,      rgba8,   IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(DLSS_PARTICLE_LAYER,       70, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(DLSS_PARTICLE_MOTION,      71, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(AUTHOR_MASK,               72, R16_UINT,            r16ui,   IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_REFLECT_FLOW_TARGET,    73, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_FLOW_FILTER,            74, R32G32_UINT,         rg32ui,  IMG_WIDTH,           IMG_HEIGHT     ) \


/* PT_PRIMARY_DIST: THE DISTANCE TO THE FIRST HIT, KEPT WHERE reflect_refract CANNOT
   REACH IT.

   PT_VIEW_DEPTH_A starts out holding exactly this, and then reflect_refract.rgen
   overwrites it with the APPARENT depth of the reflected image - the unfolded
   camera->mirror->object path length, negated as its "this pixel came through a
   mirror" marker. By the time the fog's filter pass runs, the distance from the eye
   to the REFLECTING SURFACE is gone, and that is the only part of a reflection's
   path a view-frustum-aligned froxel grid can answer for at all.

   Written once, by primary_rays.rgen, and read once, by god_rays_filter.comp.
   R16_SFLOAT declared as r32f, which is PT_VIEW_DEPTH_A's own pairing verbatim -
   this image holds the same number that one starts out holding, so it matches it
   exactly rather than introducing a second convention for one field. About 3 MB at
   1440p. */

/* Multi Frame Generation writes ONE image per generated frame, and every one of them
   must stay live until it has been presented, so there is one output image per
   supported generated frame. DLSS-G reports MultiFrameCountMax = 5 on this card, i.e.
   up to 6x. These are unscaled (post-upscale) rgba16f, so the set of five costs about
   83 MB at 1080p and 332 MB at 4K. DLSSG_MAX_GENERATED_FRAMES in DLSS.h must match. */
/* DLSS_FG_DEPTH: frame generation needs a DIFFERENT depth space than super resolution
   and ray reconstruction, so it gets its own image instead of sharing DLSS_DEPTH. The
   why is at the FG depth store in checkerboard_interleave.comp. */
/* MOTION_BLUR: scratch for the motion blur pass. A gather blur reads a
   neighbourhood of the image it is blurring, so it cannot write back into that
   image - every pixel would race against taps its neighbours are still taking.
   The pass writes here and the result is copied over the colour image
   afterwards, which is also what lets the blur be skipped for a frame without
   leaving a stale image anywhere. Same format as both possible sources so the
   copy is a straight blit. */
/* DLSS_RESPONSIVITY: Ray Reconstruction's responsivity mask ("DLSSD.ResponsivityMask",
   SDK 310.9+, Preset F / RR2): one channel, render resolution, R16F or R8_SNORM, range
   -1..1 - positive makes RR trust the current frame over its history there, negative the
   reverse, 0 changes nothing. Written every frame by the combine pass in
   checkerboard_interleave.comp (pt_dlss_animated_responsive); before that, primary_rays.rgen
   parks a per-pixel code in it for the combine (DLSS_RESPONSIVITY_CAMERA_BIAS, constants.h),
   which is why it must hold values above 1. R16_SFLOAT declared r32f,
   PT_PRIMARY_DIST's pairing, which both renderers already handle. */
/* DLSS5_MASK: DLSS 5's control mask ("DLSSNR.ControlMask", pt_dlss5_volumetric, DLSSNR.c):
   render resolution like the other guides, RGBA8 like RTX Remix's - R scales the model's
   intensity, G its local tone, B its local structure, per pixel. We write (t, t, t, 1),
   t being how much of the pixel's light is the scene rather than fog or a transparency in
   front of it (dlss5_scene_share, brdf.glsl). Written by the combine pass in
   checkerboard_interleave.comp whenever the DLSS guides are. */
/* DLSS_PARTICLE_LAYER / DLSS_PARTICLE_MOTION: pt_dlss_particle_layer - Ray Reconstruction's
   TRANSPARENCY OVERLAY ("DLSS.TransparencyLayer", RR guide 3.4.10) and its own motion vectors
   ("DLSS.TransparencyLayerMvecs"). The particles, sprites, beams and explosions in front of the
   first surface go here INSTEAD of into the colour RR denoises: it upscales this layer without
   denoising it and lays it over its output, RGB premultiplied, alpha the coverage. Render
   resolution, written straight at field 0's pixel by primary_rays.rgen - under full-resolution
   fields field 0's position IS the output position, and the layer is only on with those -
   already in the colour's storage scale; god_rays_filter.comp fogs it, the Flow pass hides it
   behind smoke. The motion image holds the dominant effect's motion in .xy with .z = 1, or 0
   where primary_rays had none to give, which the combine pass in checkerboard_interleave.comp
   fills with the surface's motion. */
/* AUTHOR_MASK: 'mat author' (mat_author.c), painting a material's maps in photo mode.
   Render resolution, indexed by the SCREEN pixel (pixel_center, as the crosshair
   readback is), written by primary_rays.rgen only while author_active: bit 0 = the
   primary surface shows the map being painted, bit 1 = its texel is inside the brush.
   tone_mapping_apply.comp outlines bit 1 over the finished picture, after the
   accumulation, so moving the brush never restarts it. Nothing reads it otherwise. */
/* PT_REFLECT_FLOW_TARGET: where the point each pixel's reflection shows WAS last frame
   (reflect_refract.rgen's new_pos_prev - an animated torch flame's point moved), the
   point reflect_flow.comp looks for in last frame's reflection. */
/* PT_FLOW_FILTER: the flow pass's volume for each pixel of a class marched below
   full resolution, before it is filtered and laid (primary_rays.rgen MARCH
   RESOLUTION FILTER): premultiplied rgb and alpha as halves, alpha's sign bit
   "the volume is in front of the pixel's effects". Field pixels, as PT_RAY_LENGTH;
   written and read only inside the flow pass's dispatches. */
#define NUM_IMAGES_BASE     75

#define LIST_IMAGES_A_B \
	IMG_DO(PT_VISBUF_PRIM_A,          NUM_IMAGES_BASE + 0,  R32G32_UINT,         rg32ui,  IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_VISBUF_PRIM_B,          NUM_IMAGES_BASE + 1,  R32G32_UINT,         rg32ui,  IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_VISBUF_BARY_A,          NUM_IMAGES_BASE + 2,  R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_VISBUF_BARY_B,          NUM_IMAGES_BASE + 3,  R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_CLUSTER_A,              NUM_IMAGES_BASE + 4,  R16_UINT,            r16ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_CLUSTER_B,              NUM_IMAGES_BASE + 5,  R16_UINT,            r16ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_BASE_COLOR_A,           NUM_IMAGES_BASE + 6,  R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_BASE_COLOR_B,           NUM_IMAGES_BASE + 7,  R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_METALLIC_A,             NUM_IMAGES_BASE + 8,  R8G8_UNORM,          rg8,     IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_METALLIC_B,             NUM_IMAGES_BASE + 9,  R8G8_UNORM,          rg8,     IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_VIEW_DEPTH_A,           NUM_IMAGES_BASE + 10, R16_SFLOAT,          r32f,    IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_VIEW_DEPTH_B,           NUM_IMAGES_BASE + 11, R16_SFLOAT,          r32f,    IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_NORMAL_A,               NUM_IMAGES_BASE + 12, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_NORMAL_B,               NUM_IMAGES_BASE + 13, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_GEO_NORMAL_A,           NUM_IMAGES_BASE + 14, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_GEO_NORMAL_B,           NUM_IMAGES_BASE + 15, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_FILTERED_SPEC_A,     NUM_IMAGES_BASE + 16, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_FILTERED_SPEC_B,     NUM_IMAGES_BASE + 17, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_MOMENTS_HF_A,   NUM_IMAGES_BASE + 18, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_MOMENTS_HF_B,   NUM_IMAGES_BASE + 19, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_TAA_A,               NUM_IMAGES_BASE + 20, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(ASVGF_TAA_B,               NUM_IMAGES_BASE + 21, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(ASVGF_RNG_SEED_A,          NUM_IMAGES_BASE + 22, R32_UINT,            r32ui,   IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(ASVGF_RNG_SEED_B,          NUM_IMAGES_BASE + 23, R32_UINT,            r32ui,   IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_COLOR_LF_SH_A,  NUM_IMAGES_BASE + 24, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_COLOR_LF_SH_B,  NUM_IMAGES_BASE + 25, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_COLOR_LF_COCG_A,NUM_IMAGES_BASE + 26, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_COLOR_LF_COCG_B,NUM_IMAGES_BASE + 27, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_GRAD_SMPL_POS_A,     NUM_IMAGES_BASE + 28, R32_UINT,            r32ui,   IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(ASVGF_GRAD_SMPL_POS_B,     NUM_IMAGES_BASE + 29, R32_UINT,            r32ui,   IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(PT_RESTIR_ID_A,            NUM_IMAGES_BASE + 30, R16_UINT,            r16ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_ID_B,            NUM_IMAGES_BASE + 31, R16_UINT,            r16ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_A,               NUM_IMAGES_BASE + 32, R32G32_UINT,         rg32ui,  IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_B,               NUM_IMAGES_BASE + 33, R32G32_UINT,         rg32ui,  IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_POS_A,       NUM_IMAGES_BASE + 34, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_POS_B,       NUM_IMAGES_BASE + 35, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_DATA_A,      NUM_IMAGES_BASE + 36, R32G32B32A32_UINT,  rgba32ui, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_DATA_B,      NUM_IMAGES_BASE + 37, R32G32B32A32_UINT,  rgba32ui, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_ORIGIN_A,    NUM_IMAGES_BASE + 38, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_ORIGIN_B,    NUM_IMAGES_BASE + 39, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_REFLECT_FLOW_A,        NUM_IMAGES_BASE + 40, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_REFLECT_FLOW_B,        NUM_IMAGES_BASE + 41, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_LAYER_LIGHT_A,         NUM_IMAGES_BASE + 42, R32_UINT,            r32ui,   IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_LAYER_LIGHT_B,         NUM_IMAGES_BASE + 43, R32_UINT,            r32ui,   IMG_WIDTH,           IMG_HEIGHT     ) \

/* PT_LAYER_LIGHT_A/B: pt_dlss_guide_albedo_share 3 - how bright each layer of a split
   pixel (field 0 the reflection, field 1 what is seen through) has been over the last
   frames, per field pixel, carried along that layer's own motion vector. Written by
   compositing.comp for split pixels only, read by the combine in
   checkerboard_interleave.comp. One word a pixel, layer_light_pack() in utils.glsl:
   the mean square root of the light as a half float, how many frames went into it,
   and the frame that wrote it - which is what makes a word nobody wrote this frame
   read as empty, so nothing has to clear the image. */

#define LIST_IMAGES_B_A \
	IMG_DO(PT_VISBUF_PRIM_B,          NUM_IMAGES_BASE + 0,  R32G32_UINT,         rg32ui,  IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_VISBUF_PRIM_A,          NUM_IMAGES_BASE + 1,  R32G32_UINT,         rg32ui,  IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_VISBUF_BARY_B,          NUM_IMAGES_BASE + 2,  R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_VISBUF_BARY_A,          NUM_IMAGES_BASE + 3,  R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_CLUSTER_B,              NUM_IMAGES_BASE + 4,  R16_UINT,            r16ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_CLUSTER_A,              NUM_IMAGES_BASE + 5,  R16_UINT,            r16ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_BASE_COLOR_B,           NUM_IMAGES_BASE + 6,  R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_BASE_COLOR_A,           NUM_IMAGES_BASE + 7,  R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_METALLIC_B,             NUM_IMAGES_BASE + 8,  R8G8_UNORM,          rg8,     IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_METALLIC_A,             NUM_IMAGES_BASE + 9,  R8G8_UNORM,          rg8,     IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_VIEW_DEPTH_B,           NUM_IMAGES_BASE + 10, R16_SFLOAT,          r32f,    IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_VIEW_DEPTH_A,           NUM_IMAGES_BASE + 11, R16_SFLOAT,          r32f,    IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_NORMAL_B,               NUM_IMAGES_BASE + 12, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_NORMAL_A,               NUM_IMAGES_BASE + 13, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_GEO_NORMAL_B,           NUM_IMAGES_BASE + 14, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_GEO_NORMAL_A,           NUM_IMAGES_BASE + 15, R32_UINT,            r32ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_FILTERED_SPEC_B,     NUM_IMAGES_BASE + 16, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_FILTERED_SPEC_A,     NUM_IMAGES_BASE + 17, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_MOMENTS_HF_B,   NUM_IMAGES_BASE + 18, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_MOMENTS_HF_A,   NUM_IMAGES_BASE + 19, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_TAA_B,               NUM_IMAGES_BASE + 20, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(ASVGF_TAA_A,               NUM_IMAGES_BASE + 21, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_TAA,       IMG_HEIGHT_TAA ) \
	IMG_DO(ASVGF_RNG_SEED_B,          NUM_IMAGES_BASE + 22, R32_UINT,            r32ui,   IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(ASVGF_RNG_SEED_A,          NUM_IMAGES_BASE + 23, R32_UINT,            r32ui,   IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_COLOR_LF_SH_B,  NUM_IMAGES_BASE + 24, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_COLOR_LF_SH_A,  NUM_IMAGES_BASE + 25, R16G16B16A16_SFLOAT, rgba16f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_COLOR_LF_COCG_B,NUM_IMAGES_BASE + 26, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_HIST_COLOR_LF_COCG_A,NUM_IMAGES_BASE + 27, R16G16_SFLOAT,       rg16f,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(ASVGF_GRAD_SMPL_POS_B,     NUM_IMAGES_BASE + 28, R32_UINT,            r32ui,   IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(ASVGF_GRAD_SMPL_POS_A,     NUM_IMAGES_BASE + 29, R32_UINT,            r32ui,   IMG_WIDTH_GRAD_MGPU, IMG_HEIGHT_GRAD) \
	IMG_DO(PT_RESTIR_ID_B,            NUM_IMAGES_BASE + 30, R16_UINT,            r16ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_ID_A,            NUM_IMAGES_BASE + 31, R16_UINT,            r16ui,   IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_B,               NUM_IMAGES_BASE + 32, R32G32_UINT,         rg32ui,  IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_A,               NUM_IMAGES_BASE + 33, R32G32_UINT,         rg32ui,  IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_POS_B,       NUM_IMAGES_BASE + 34, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_POS_A,       NUM_IMAGES_BASE + 35, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_DATA_B,      NUM_IMAGES_BASE + 36, R32G32B32A32_UINT,  rgba32ui, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_DATA_A,      NUM_IMAGES_BASE + 37, R32G32B32A32_UINT,  rgba32ui, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_ORIGIN_B,    NUM_IMAGES_BASE + 38, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_RESTIR_GI_ORIGIN_A,    NUM_IMAGES_BASE + 39, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH_MGPU,      IMG_HEIGHT     ) \
	IMG_DO(PT_REFLECT_FLOW_B,        NUM_IMAGES_BASE + 40, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_REFLECT_FLOW_A,        NUM_IMAGES_BASE + 41, R32G32B32A32_SFLOAT, rgba32f, IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_LAYER_LIGHT_B,         NUM_IMAGES_BASE + 42, R32_UINT,            r32ui,   IMG_WIDTH,           IMG_HEIGHT     ) \
	IMG_DO(PT_LAYER_LIGHT_A,         NUM_IMAGES_BASE + 43, R32_UINT,            r32ui,   IMG_WIDTH,           IMG_HEIGHT     ) \

#define NUM_IMAGES (NUM_IMAGES_BASE + 44) /* this really sucks but I don't know how to fix it
                                             counting with enum does not work in GLSL */

// todo: make naming consistent!
#define GLOBAL_TEXTURES_TEX_ARR_BINDING_IDX  0
#define BINDING_OFFSET_IMAGES     (1 + GLOBAL_TEXTURES_TEX_ARR_BINDING_IDX)
#define BINDING_OFFSET_TEXTURES   (BINDING_OFFSET_IMAGES + NUM_IMAGES)
#define BINDING_OFFSET_BLUE_NOISE (BINDING_OFFSET_TEXTURES + NUM_IMAGES)
#define BINDING_OFFSET_ENVMAP     (BINDING_OFFSET_BLUE_NOISE + 1)
#define BINDING_OFFSET_PHYSICAL_SKY (BINDING_OFFSET_ENVMAP + 1)
#define BINDING_OFFSET_PHYSICAL_SKY_IMG (BINDING_OFFSET_PHYSICAL_SKY + 1)
#define BINDING_OFFSET_SKY_TRANSMITTANCE (BINDING_OFFSET_PHYSICAL_SKY_IMG + 1)
#define BINDING_OFFSET_SKY_SCATTERING (BINDING_OFFSET_SKY_TRANSMITTANCE + 1)
#define BINDING_OFFSET_SKY_IRRADIANCE (BINDING_OFFSET_SKY_SCATTERING + 1)
#define BINDING_OFFSET_SKY_CLOUDS (BINDING_OFFSET_SKY_IRRADIANCE + 1)
#define BINDING_OFFSET_TERRAIN_ALBEDO (BINDING_OFFSET_SKY_CLOUDS + 1)
#define BINDING_OFFSET_TERRAIN_NORMALS (BINDING_OFFSET_TERRAIN_ALBEDO + 1)
#define BINDING_OFFSET_TERRAIN_DEPTH (BINDING_OFFSET_TERRAIN_NORMALS + 1)
#define BINDING_OFFSET_TERRAIN_SHADOWMAP (BINDING_OFFSET_TERRAIN_DEPTH + 1)
// NVIDIA Flow's fire and smoke: the density atlas, its block table and the
// FlowParams that describe them - see flow.c and flow_common.glsl, which
// declares them - and what flow_lights.comp adds up of their glow, and
// which bricks of each block flow_occupancy.comp found anything in.
#define BINDING_OFFSET_FLOW_DENSITY (BINDING_OFFSET_TERRAIN_SHADOWMAP + 1)
#define BINDING_OFFSET_FLOW_TABLE (BINDING_OFFSET_FLOW_DENSITY + 1)
#define BINDING_OFFSET_FLOW_PARAMS (BINDING_OFFSET_FLOW_TABLE + 1)
#define BINDING_OFFSET_FLOW_LIGHTS (BINDING_OFFSET_FLOW_PARAMS + 1)
#define BINDING_OFFSET_FLOW_OCCUPANCY (BINDING_OFFSET_FLOW_LIGHTS + 1)
// The world's light on the smoke, see flow_ambient.comp.
#define BINDING_OFFSET_FLOW_AMBIENT (BINDING_OFFSET_FLOW_OCCUPANCY + 1)


#ifndef VKPT_SHADER
/***************************************************************************/
/* HOST CODE                                                               */
/***************************************************************************/

#if MAX_RIMAGES != NUM_GLOBAL_TEXTUES
#error need to fix the constant here as well
#endif


enum QVK_IMAGES {
#define IMG_DO(_name, ...) \
	VKPT_IMG_##_name,
	LIST_IMAGES
	LIST_IMAGES_A_B
#undef IMG_DO
	NUM_VKPT_IMAGES
};

typedef char compile_time_check_num_images[(NUM_IMAGES == NUM_VKPT_IMAGES)*2-1];

#elif defined(GLOBAL_TEXTURES_DESC_SET_IDX)
/***************************************************************************/
/* SHADER CODE                                                             */
/***************************************************************************/

/* general texture array for world, etc */
#ifdef VKPT_D3D12
/* D3D12 (src/refresh/d3d12) cannot take a combined-sampler array this big:
   through HLSL it becomes a parallel array of NUM_GLOBAL_TEXTUES samplers, and
   a shader-visible sampler heap holds 2048. So there it is separate images,
   the four samplers textures.c chooses from (D3D12_GLOBAL_SAMPLER_* in
   d3d12/d3d12.h, same order), and a byte per image saying which - the choice
   textures.c makes when it writes each image's descriptor. The bindings are
   D3D12-only; Vulkan never sees them. */
#define D3D12_NUM_GLOBAL_SAMPLERS 4
// D3D12_GLOBAL_SAMPLER_* (d3d12/bindings.h), the two global_textureGrad needs
#define D3D12_SAMPLER_DEFAULT              0
#define D3D12_SAMPLER_NEAREST_MIPMAP_ANISO 2
#define BINDING_OFFSET_D3D12_SAMPLERS      900
#define BINDING_OFFSET_D3D12_SAMPLER_INDEX 901
layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = GLOBAL_TEXTURES_TEX_ARR_BINDING_IDX
) uniform texture2D global_textures_d3d12[];
layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_D3D12_SAMPLERS
) uniform sampler global_samplers_d3d12[D3D12_NUM_GLOBAL_SAMPLERS];
layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_D3D12_SAMPLER_INDEX,
	std430
) readonly buffer GlobalSamplerIndexD3D12 {
	uint global_sampler_index_d3d12[]; // 4 images per word, 8 bits each
};
uint global_sampler_of_d3d12(uint idx)
{
	return (global_sampler_index_d3d12[idx >> 2] >> ((idx & 3u) * 8u)) & 0xffu;
}
#define GLOBAL_TEX(idx) sampler2D(global_textures_d3d12[nonuniformEXT(idx)],                                   global_samplers_d3d12[nonuniformEXT(global_sampler_of_d3d12(idx))])
#else
layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = GLOBAL_TEXTURES_TEX_ARR_BINDING_IDX
) uniform sampler2D global_texture_descriptors[];
#define GLOBAL_TEX(idx) global_texture_descriptors[nonuniformEXT(idx)]
#endif

#define SAMPLER_r16ui    usampler2D
#define SAMPLER_r32ui    usampler2D
#define SAMPLER_rg32ui   usampler2D
#define SAMPLER_rgba32ui usampler2D
#define SAMPLER_r32i     isampler2D
#define SAMPLER_r32f     sampler2D
#define SAMPLER_rg32f    sampler2D
#define SAMPLER_rg16f    sampler2D
#define SAMPLER_rgba32f  sampler2D
#define SAMPLER_rgba16f  sampler2D
#define SAMPLER_rgba8    sampler2D
#define SAMPLER_r8       sampler2D
#define SAMPLER_rg8      sampler2D

#define IMAGE_r16ui    uimage2D
#define IMAGE_r32ui    uimage2D
#define IMAGE_rg32ui   uimage2D
#define IMAGE_rgba32ui uimage2D
#define IMAGE_r32i     iimage2D
#define IMAGE_r32f     image2D
#define IMAGE_rg32f    image2D
#define IMAGE_rg16f    image2D
#define IMAGE_rgba32f  image2D
#define IMAGE_rgba16f  image2D
#define IMAGE_rgba8    image2D
#define IMAGE_r8       image2D
#define IMAGE_rg8      image2D

/* framebuffer images */
#define IMG_DO(_name, _binding, _vkformat, _glslformat, _w, _h) \
	layout(set = GLOBAL_TEXTURES_DESC_SET_IDX, binding = BINDING_OFFSET_IMAGES + _binding, _glslformat) \
	uniform IMAGE_##_glslformat IMG_##_name;
LIST_IMAGES
LIST_IMAGES_A_B
#undef IMG_DO

/* framebuffer textures */
#define IMG_DO(_name, _binding, _vkformat, _glslformat, _w, _h) \
	layout(set = GLOBAL_TEXTURES_DESC_SET_IDX, binding = BINDING_OFFSET_TEXTURES + _binding) \
	uniform SAMPLER_##_glslformat TEX_##_name;
LIST_IMAGES
LIST_IMAGES_A_B
#undef IMG_DO

layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_BLUE_NOISE
) uniform sampler2DArray TEX_BLUE_NOISE;

layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_ENVMAP
) uniform samplerCube TEX_ENVMAP;

layout(
    set = GLOBAL_TEXTURES_DESC_SET_IDX,
    binding = BINDING_OFFSET_PHYSICAL_SKY
) uniform samplerCube TEX_PHYSICAL_SKY;

layout(
    set = GLOBAL_TEXTURES_DESC_SET_IDX,
    binding = BINDING_OFFSET_PHYSICAL_SKY_IMG,
    rgba16f
)
#ifdef VKPT_D3D12
/* HLSL has no writable cube type; D3D12 writes a cube's six faces through a
   Texture2DArray UAV, and imageStore(ivec3(x, y, face)) means the same thing. */
uniform image2DArray IMG_PHYSICAL_SKY;
#else
uniform imageCube IMG_PHYSICAL_SKY;
#endif

//#precomputed_sky begin

layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_SKY_TRANSMITTANCE
) uniform sampler2D TEX_SKY_TRANSMITTANCE;

layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_SKY_SCATTERING
) uniform sampler3D TEX_SKY_SCATTERING;

layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_SKY_IRRADIANCE
) uniform sampler2D TEX_SKY_IRRADIANCE;

layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_SKY_CLOUDS
) uniform sampler3D TEX_SKY_CLOUDS;

layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_TERRAIN_ALBEDO
) uniform samplerCube IMG_TERRAIN_ALBEDO;

layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_TERRAIN_NORMALS
) uniform samplerCube IMG_TERRAIN_NORMALS;

layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_TERRAIN_DEPTH
) uniform samplerCube IMG_TERRAIN_DEPTH;

layout(
	set = GLOBAL_TEXTURES_DESC_SET_IDX,
	binding = BINDING_OFFSET_TERRAIN_SHADOWMAP
) uniform sampler2D TEX_TERRAIN_SHADOWMAP;
//#precomputed_sky end

vec4
global_texture(uint idx, vec2 tex_coord)
{
	if(idx >= NUM_GLOBAL_TEXTUES)
		return vec4(1, 0, 1, 0);
	return texture(GLOBAL_TEX(idx), tex_coord);
}

vec4
global_textureLod(uint idx, vec2 tex_coord, float lod)
{
	if(idx >= NUM_GLOBAL_TEXTUES)
		return vec4(1, 1, 0, 0);
	return textureLod(GLOBAL_TEX(idx), tex_coord, lod);
}

vec4
global_textureGrad(uint idx, vec2 tex_coord, vec2 d_x, vec2 d_y)
{
	if(idx >= NUM_GLOBAL_TEXTUES)
		return vec4(1, 1, 0, 0);
#ifdef VKPT_D3D12
	/* pt_nearest 1 / 3 - NEAREST MAGNIFICATION, ANISOTROPIC MINIFICATION - on
	   D3D12. Vulkan has that sampler (textures.c tex_sampler_nearest_mipmap_aniso);
	   D3D12 has no filter with point magnification and anisotropic minification,
	   so its stand-in (d3d12/bindings.c) is point mag / trilinear min WITHOUT
	   anisotropy - and a face seen edge-on then took the mip of its squashed
	   axis in both: the Quake lamp's whole side read as its bright band (Matt,
	   2026-11-23, "that whole side of the light is reading as emissive"), and the
	   rerelease nailgun's barrel sides as the flash glow its emissive map's small
	   mips smear over the gun.

	   So here it is done as Vulkan's hardware does it: the footprint the 16x
	   anisotropic filter resolves to (lambda = log2 of it) decides. At or under
	   one texel the texture is magnified: the one texel under the point, read at
	   its centre from mip 0. Over it: the anisotropic sampler with these
	   gradients. Explicit-mip reads (global_textureLod) take no anisotropy on
	   either renderer and keep the stand-in sampler. */
	if (global_sampler_of_d3d12(idx) == D3D12_SAMPLER_NEAREST_MIPMAP_ANISO)
	{
		const vec2 size = vec2(textureSize(sampler2D(global_textures_d3d12[nonuniformEXT(idx)],
			global_samplers_d3d12[D3D12_SAMPLER_DEFAULT]), 0));
		const float rho_x = length(d_x * size);
		const float rho_y = length(d_y * size);
		const float footprint = max(min(rho_x, rho_y), max(rho_x, rho_y) * (1.0 / 16.0));
		if (footprint <= 1.0)
			return textureLod(sampler2D(global_textures_d3d12[nonuniformEXT(idx)],
				global_samplers_d3d12[D3D12_SAMPLER_DEFAULT]), (floor(tex_coord * size) + 0.5) / size, 0.0);
		return textureGrad(sampler2D(global_textures_d3d12[nonuniformEXT(idx)],
			global_samplers_d3d12[D3D12_SAMPLER_DEFAULT]), tex_coord, d_x, d_y);
	}
#endif
	return textureGrad(GLOBAL_TEX(idx), tex_coord, d_x, d_y);
}

ivec2
global_textureSize(uint idx, int level)
{
	if(idx >= NUM_GLOBAL_TEXTUES)
		return ivec2(0);
	return textureSize(GLOBAL_TEX(idx), level);
}

int
global_textureQueryLevels(uint idx)
{
	if(idx >= NUM_GLOBAL_TEXTUES)
		return 1;
	return textureQueryLevels(GLOBAL_TEX(idx));
}

bool
is_waterUBO(uint material)
{
	return (material & MATERIAL_KIND_MASK) == MATERIAL_KIND_WATER;
}


#endif


#endif /*_TEXTURES_H_*/
// vim: shiftwidth=4 noexpandtab tabstop=4 cindent
