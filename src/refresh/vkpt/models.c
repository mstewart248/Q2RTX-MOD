/*
Copyright (C) 2018 Christoph Schied
Copyright (C) 2018 Florian Simon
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

/*
Copyright (C) 2003-2006 Andrey Nazarov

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

#include "vkpt.h"
#include "color.h"

#include "format/md2.h"
#include "format/md3.h"
#include "format/sp2.h"
#include "material.h"
#include "format/iqm.h"
#include "common/d3model.h"
#include "common/d3material.h"
#include <assert.h>

#if MAX_ALIAS_VERTS > TESS_MAX_VERTICES
#error TESS_MAX_VERTICES
#endif

#if MD2_MAX_TRIANGLES > TESS_MAX_INDICES / 3
#error TESS_MAX_INDICES
#endif

/* One emissive texel as vkpt_extract_emissive_texture_info sums them for the
   map's light_color: sRGB decoded, plus EMISSIVE_TRANSFORM_BIAS, not below 0. */
static bool emissive_texel(const image_t *img, int x, int y, vec3_t sum)
{
	const int w = img->upload_width, h = img->upload_height;
	x %= w; if (x < 0) x += w;
	y %= h; if (y < 0) y += h;
	const byte *p = img->pix_data + ((size_t)y * w + x) * 4;
	bool glows = false;
	for (int c = 0; c < 3; c++)
	{
		const float v = max(0.f, decode_srgb(p[c]) + (float)EMISSIVE_TRANSFORM_BIAS);
		sum[c] += v;
		glows |= v > 0.f;
	}
	return glows;
}

/* WHAT ONE TRIANGLE OF A GLOWING SKIN EMITS: the mean of the emissive map over
   the texels its texture coordinates cover (texel centres inside it; a sliver
   that covers none is read at its corners and centre). False when it covers no
   glow at all, or the pixels are not there to read (the caller then spreads the
   map's mean over the whole mesh, as before).

   Matt, 2026-11-21: a Quake model with a couple of small glowing spots lit the
   floor all round it. Every triangle of a LIGHT skin was a light poly with the
   map's light_color - its glow averaged over the bounding box of its glowing
   texels - at full strength: the area fraction meant to dim it went into
   light_poly_t.emissive_factor, which copy_light only reads for a Quake III
   glow. So the whole body glowed as a lamp. Since 11-21 animated models (every
   monster) make light polys too, which is when it showed. */
/* (box), if wanted: the glowing texels' box among the ones it covers - x0 y0 x1
   y1, inclusive, in its own texel space (not wrapped round the map); x0 > x1
   when it covers none that glow (a sliver read at its corners included). */
static bool triangle_emission_box(const image_t *img, const float *ta, const float *tb, const float *tc, vec3_t out,
	int *box)
{
	VectorClear(out);
	if (box)
	{
		box[0] = box[1] = INT_MAX;
		box[2] = box[3] = INT_MIN;
	}
	if (!img || !img->pix_data || img->pixel_format != PF_R8G8B8A8_UNORM
		|| img->upload_width <= 0 || img->upload_height <= 0)
		return false;

	const int w = img->upload_width, h = img->upload_height;
	const float x[3] = { ta[0] * w, tb[0] * w, tc[0] * w };
	const float y[3] = { ta[1] * h, tb[1] * h, tc[1] * h };
	const float minx = min(x[0], min(x[1], x[2])), maxx = max(x[0], max(x[1], x[2]));
	const float miny = min(y[0], min(y[1], y[2])), maxy = max(y[0], max(y[1], y[2]));
	if (!(maxx - minx <= 4.f * w && maxy - miny <= 4.f * h))
		return false;   // tiled far past the map (or not a number): the mean, below

	// twice the signed area: the edge tests below take either winding
	const float area2 = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
	vec3_t sum = { 0.f, 0.f, 0.f };
	int count = 0;
	if (fabsf(area2) > 1e-6f)
	{
		const float sign = area2 > 0.f ? 1.f : -1.f;
		for (int py = (int)floorf(miny); py < (int)ceilf(maxy); py++)
		{
			const float cy = py + 0.5f;
			for (int px = (int)floorf(minx); px < (int)ceilf(maxx); px++)
			{
				const float cx = px + 0.5f;
				const float e0 = ((x[1] - x[0]) * (cy - y[0]) - (y[1] - y[0]) * (cx - x[0])) * sign;
				const float e1 = ((x[2] - x[1]) * (cy - y[1]) - (y[2] - y[1]) * (cx - x[1])) * sign;
				const float e2 = ((x[0] - x[2]) * (cy - y[2]) - (y[0] - y[2]) * (cx - x[2])) * sign;
				if (e0 < 0.f || e1 < 0.f || e2 < 0.f)
					continue;
				if (emissive_texel(img, px, py, sum) && box)
				{
					box[0] = min(box[0], px);
					box[1] = min(box[1], py);
					box[2] = max(box[2], px);
					box[3] = max(box[3], py);
				}
				count++;
			}
		}
	}
	if (count == 0)
	{
		for (int k = 0; k < 3; k++)
			emissive_texel(img, (int)floorf(x[k]), (int)floorf(y[k]), sum);
		emissive_texel(img, (int)floorf((x[0] + x[1] + x[2]) / 3.f), (int)floorf((y[0] + y[1] + y[2]) / 3.f), sum);
		count = 4;
	}

	VectorScale(sum, 1.f / (float)count, out);
	return out[0] > 0.f || out[1] > 0.f || out[2] > 0.f;
}

static bool triangle_emission(const image_t *img, const float *ta, const float *tb, const float *tc, vec3_t out)
{
	return triangle_emission_box(img, ta, tb, tc, out, NULL);
}

// the same for a map's light polys (bsp_mesh.c collect_one_light_poly, pt_light_texel_mean)
bool vkpt_triangle_emission(const image_t *img, const float *ta, const float *tb, const float *tc, vec3_t out)
{
	return triangle_emission(img, ta, tb, tc, out);
}

/* GLOW-CLIPPED MODEL LIGHTS (pt_light_model_clip 1). A light poly is shone on
   from a point picked anywhere on it, and with per-texel light (pt_light_texel)
   that point is lit only where its texels glow. A model's light polys were its
   whole glowing triangles: commoutside's crates wear a 6 x 5 texel lamp on four
   bevel triangles of ~80 square units each, the lamp 1.7% of each - so 98 picks
   in 100 landed dark and the rest shone ~60 times over: the floor under them
   speckled, worse than with is_light 0 (Matt, 2026-12-09: "it's only indirect
   light"). A map's lights are cut to their glowing texels' box as the map loads
   (bsp_mesh.c collect_one_light_poly); a model's are now too: a triangle whose
   glow is a box inside it gives the box's part of it - the triangle clipped to
   the box in texture space, fanned - each piece shining its own texels' mean.
   The power is the same (mean x area), only where it comes from changes. A
   skeletal model's stay whole (its polys are posed from their three vertexes).
   0: whole triangles, as before. Live: the models' lights are made again. */
static cvar_t *cvar_pt_light_model_clip;

static void models_relight_all(void);

static void light_model_clip_changed(cvar_t *self)
{
	(void)self;
	models_relight_all();
}

static bool light_model_clip(void)
{
	if (!cvar_pt_light_model_clip)
	{
		cvar_pt_light_model_clip = Cvar_Get("pt_light_model_clip", "1", 0);
		cvar_pt_light_model_clip->changed = light_model_clip_changed;
	}
	return cvar_pt_light_model_clip->integer != 0;
}

// a piece of a mesh's glowing triangle that becomes a light poly
typedef struct {
	int mesh, tri;
	bool whole;             // the triangle itself (its own vertexes)
	float bary[3][3];       // each corner: the weights of the triangle's vertexes 0, 1, 2
	float st[3][2];         // each corner's texture coordinates
	vec3_t emit;            // what it emits: its texels' mean
} model_light_piece_t;

// a polygon's corner in texel space, with its weights of the triangle's vertexes
typedef struct {
	float s, t;
	float b[3];
} glow_corner_t;

#define GLOW_CLIP_CORNERS   8   // a triangle cut by four lines has seven at most

// (in) cut to the side of a line where sign * (s or t - value) >= 0
static int glow_clip(const glow_corner_t *in, int n, bool along_t, float value, float sign, glow_corner_t *out)
{
	int m = 0;
	for (int i = 0; i < n; i++)
	{
		const glow_corner_t *a = in + i, *b = in + (i + 1) % n;
		const float da = sign * ((along_t ? a->t : a->s) - value);
		const float db = sign * ((along_t ? b->t : b->s) - value);
		if (da >= 0.f && m < GLOW_CLIP_CORNERS)
			out[m++] = *a;
		if ((da >= 0.f) != (db >= 0.f) && m < GLOW_CLIP_CORNERS)
		{
			const float f = da / (da - db);
			glow_corner_t *c = out + m++;
			c->s = a->s + (b->s - a->s) * f;
			c->t = a->t + (b->t - a->t) * f;
			for (int k = 0; k < 3; k++)
				c->b[k] = a->b[k] + (b->b[k] - a->b[k]) * f;
		}
	}
	return m;
}

static model_light_piece_t *push_piece(model_light_piece_t **pieces, int *num, int *alloc)
{
	if (*num == *alloc)
	{
		*alloc = *alloc ? *alloc * 2 : 64;
		*pieces = Z_Realloc(*pieces, sizeof(model_light_piece_t) * *alloc);
	}
	model_light_piece_t *p = *pieces + (*num)++;
	memset(p, 0, sizeof(*p));
	return p;
}

/* A mesh's glowing pieces drawn with emissive map (img), added to (pieces): each
   glowing triangle whole, or - clip - the part of it its glow box covers. A map
   whose pixels cannot be read spreads its mean over the whole mesh: light_color
   (over its glowing texels' box) times that box's share of the map. */
static void mesh_light_pieces(const maliasmesh_t *mesh, int mesh_idx, const image_t *img, bool clip,
	model_light_piece_t **pieces, int *num, int *alloc)
{
	const bool readable = mesh->tex_coords && img->pix_data && img->pixel_format == PF_R8G8B8A8_UNORM;
	vec3_t mean;
	VectorScale(img->light_color,
		(img->max_light_texcoord[0] - img->min_light_texcoord[0]) *
		(img->max_light_texcoord[1] - img->min_light_texcoord[1]), mean);
	const float w = (float)img->upload_width, h = (float)img->upload_height;

	for (int tri = 0; tri < mesh->numtris; tri++)
	{
		const int *ix = mesh->indices + tri * 3;
		float st[3][2] = { { 0 } };
		if (mesh->tex_coords)
			for (int k = 0; k < 3; k++)
			{
				st[k][0] = mesh->tex_coords[ix[k]][0];
				st[k][1] = mesh->tex_coords[ix[k]][1];
			}

		vec3_t emit;
		int box[4];
		if (readable)
		{
			if (!triangle_emission_box(img, st[0], st[1], st[2], emit, box))
				continue;   // read, and dark
		}
		else
		{
			VectorCopy(mean, emit);
			if (emit[0] <= 0.f && emit[1] <= 0.f && emit[2] <= 0.f)
				continue;
		}

		/* the glow box, a texel past its last: cut it out when the triangle's
		   corners reach past it and it is under half the triangle */
		glow_corner_t poly[GLOW_CLIP_CORNERS], tmp[GLOW_CLIP_CORNERS];
		for (int k = 0; k < 3; k++)
		{
			poly[k].s = st[k][0] * w;
			poly[k].t = st[k][1] * h;
			VectorClear(poly[k].b);
			poly[k].b[k] = 1.f;
		}
		int n = 0;
		if (readable && clip && box[0] <= box[2] && box[1] <= box[3])
		{
			const float lo_s = (float)box[0], lo_t = (float)box[1];
			const float hi_s = (float)box[2] + 1.f, hi_t = (float)box[3] + 1.f;
			const float tri_texels = 0.5f * fabsf((poly[1].s - poly[0].s) * (poly[2].t - poly[0].t)
				- (poly[2].s - poly[0].s) * (poly[1].t - poly[0].t));
			bool reaches = false;
			for (int k = 0; k < 3; k++)
				reaches |= poly[k].s < lo_s || poly[k].s > hi_s || poly[k].t < lo_t || poly[k].t > hi_t;
			if (reaches && (hi_s - lo_s) * (hi_t - lo_t) < 0.5f * tri_texels)
			{
				n = glow_clip(poly, 3, false, lo_s, 1.f, tmp);
				n = glow_clip(tmp, n, false, hi_s, -1.f, poly);
				n = glow_clip(poly, n, true, lo_t, 1.f, tmp);
				n = glow_clip(tmp, n, true, hi_t, -1.f, poly);
			}
		}

		const int before = *num;
		for (int i = 1; i + 1 < n; i++)
		{
			const glow_corner_t *c[3] = { poly, poly + i, poly + i + 1 };
			const float area2 = (c[1]->s - c[0]->s) * (c[2]->t - c[0]->t) - (c[2]->s - c[0]->s) * (c[1]->t - c[0]->t);
			if (fabsf(area2) < 1e-4f)
				continue;
			float pst[3][2];
			for (int k = 0; k < 3; k++)
			{
				pst[k][0] = c[k]->s / w;
				pst[k][1] = c[k]->t / h;
			}
			vec3_t pemit;
			if (!triangle_emission(img, pst[0], pst[1], pst[2], pemit))
				continue;
			model_light_piece_t *p = push_piece(pieces, num, alloc);
			p->mesh = mesh_idx;
			p->tri = tri;
			memcpy(p->st, pst, sizeof(pst));
			for (int k = 0; k < 3; k++)
				VectorCopy(c[k]->b, p->bary[k]);
			VectorCopy(pemit, p->emit);
		}
		if (*num > before)
			continue;

		// the whole triangle (nothing cut, or nothing came of the cut)
		model_light_piece_t *p = push_piece(pieces, num, alloc);
		p->mesh = mesh_idx;
		p->tri = tri;
		p->whole = true;
		memcpy(p->st, st, sizeof(st));
		for (int k = 0; k < 3; k++)
			p->bary[k][k] = 1.f;
		VectorCopy(emit, p->emit);
	}
}

/* One light poly from a glowing piece of a mesh in one frame, with material
   mat (extract_model_lights, vkpt_model_swap_lights). verts: a whole
   triangle's three vertexes in iqmData's arrays for a skeletal model, else
   NULL. (light) is zeroed memory. */
static void make_model_light_poly(const model_t *model, const maliasmesh_t *mesh, const model_light_piece_t *piece,
	int frame, const pbr_material_t *mat, light_poly_t *light, uint32_t *verts)
{
	const int *ix = mesh->indices + piece->tri * 3;
	assert(ix[0] < mesh->numverts);
	assert(ix[1] < mesh->numverts);
	assert(ix[2] < mesh->numverts);

	// each corner: the triangle's vertexes, weighted (a whole one's are its own)
	const vec3_t *pos = mesh->positions + (size_t)frame * mesh->numverts;
	for (int k = 0; k < 3; k++)
	{
		float *out = light->positions + k * 3;
		if (piece->whole)
		{
			VectorCopy(pos[ix[k]], out);
			continue;
		}
		VectorClear(out);
		for (int j = 0; j < 3; j++)
			VectorMA(out, piece->bary[k][j], pos[ix[j]], out);
	}

	// its vertexes in iqmData's arrays, which the mesh's point into
	if (verts)
	{
		const uint32_t base = (uint32_t)(mesh->positions - (const vec3_t *)model->iqmData->positions);
		verts[0] = base + (uint32_t)ix[0];
		verts[1] = base + (uint32_t)ix[1];
		verts[2] = base + (uint32_t)ix[2];
	}

	// Cluster is assigned after model instancing and transformation
	light->cluster = -1;

	light->material = (pbr_material_t *)mat;
	// this memory is zeroed, and 0 is a legitimate "no fog from this light" -
	// so the unset sentinel has to be written, not assumed
	light->volumetric_scale = LIGHT_VOLUMETRIC_SCALE_UNSET;

	// its own glow; copy_light scales it by the material's emissive and light factors
	VectorCopy(piece->emit, light->color);
	light->emissive_factor = 1.f;

	/* PER-TEXEL LIGHT (light_poly_t texel_image, pt_light_texel): where its
	   corners sit on the skin, and the texels its colour is the mean of.
	   An unread skin keeps no image and shines flat. */
	if (mesh->tex_coords)
	{
		for (int k = 0; k < 3; k++)
		{
			light->q3_uv[k * 2 + 0] = piece->st[k][0];
			light->q3_uv[k * 2 + 1] = piece->st[k][1];
		}
		const image_t *img = mat->image_emissive;
		if (img->pix_data && img->pixel_format == PF_R8G8B8A8_UNORM)
		{
			light->texel_image = img;
			VectorCopy(piece->emit, light->texel_mean);
		}
	}

	get_triangle_off_center(light->positions, light->off_center, NULL, 1.f);
}

static void extract_model_lights(model_t* model)
{
	// Count the triangles in the model that have a material with the is_light flag set

	int num_lit_tris = 0;

	for (int mesh_idx = 0; mesh_idx < model->nummeshes; mesh_idx++)
	{
		const maliasmesh_t* mesh = model->meshes + mesh_idx;
		for (int skin_idx = 0; skin_idx < mesh->numskins; skin_idx++)
		{
			const pbr_material_t* mat = mesh->materials[skin_idx];
			if ((mat->flags & MATERIAL_FLAG_LIGHT) != 0 && mat->image_emissive)
			{
				if (mesh->numskins != 1)
				{
					Com_DPrintf("Warning: model %s mesh %d has LIGHT material(s) but more than 1 skin (%d), "
						"which is unsupported.\n", model->name, mesh_idx, mesh->numskins);
					return;
				}

				num_lit_tris += mesh->numtris;
			}
		}
	}

	// If there are no light triangles, there's nothing to do
	if (num_lit_tris == 0)
		return;

	// Validate our current implementation limitations, give warnings if they are hit

	/* A SKELETAL MODEL'S LIGHTS. They used to be refused: an .md5's glowing
	   triangles are wherever its joints put them this frame, and a light poly
	   was fixed in the model. A Doom 3 swinging lamp (env_swinglight_*, an
	   articulated figure: models/md5/environments/swinglight_long.md5mesh) lit
	   nothing, and 'mat is_light 1' on its tube did nothing either (Matt,
	   2026-11-28, #104). Now each light poly keeps its three vertexes
	   (light_poly_verts), and main.c poses them every frame with the bone
	   matrices the mesh is drawn with (skinned_model_lights, pt_light_skinned). */
	const bool skeletal = model->iqmData && model->iqmData->blend_weights && model->iqmData->blend_indices
		&& model->iqmData->positions;

	/* A vertex-animated model (md2, md3, a Quake 1 .mdl) keeps one set of light
	   triangles per frame, frame after frame: num_light_polys is one frame's,
	   model_light_polys (main.c) picks the entity's. Quake 1's torches are
	   flame.mdl's 6 frames and flame2.mdl's 17, and they are the room's light
	   (11-21: Matt's torches glowed and lit nothing - more than one frame used
	   to mean no light at all). An IQM's positions are its one bind pose. */
	const int frames = model->iqmData ? 1 : max(model->numframes, 1);
	if (model->iqmData && !skeletal && model->numframes > 1)
	{
		Com_DPrintf("Warning: model %s has LIGHT material(s) but more than 1 animation frame, "
			"which is unsupported.\n", model->name);
		return;
	}

	/* What each glowing piece emits (triangle_emission), measured once from the
	   texture coordinates - the same in every frame - and only the ones that
	   glow become light polys, the same set in every frame (mesh_light_pieces:
	   cut to their glow, GLOW-CLIPPED MODEL LIGHTS). */
	model_light_piece_t *pieces = NULL;
	int num_lights = 0, alloc = 0;
	const bool clip = !skeletal && light_model_clip();
	for (int mesh_idx = 0; mesh_idx < model->nummeshes; mesh_idx++)
	{
		const maliasmesh_t* mesh = model->meshes + mesh_idx;
		const pbr_material_t* mat = mesh->numskins ? mesh->materials[0] : NULL;
		if (!mat || (mat->flags & MATERIAL_FLAG_LIGHT) == 0 || !mat->image_emissive)
			continue;
		assert(mesh->numskins == 1);
		assert(mesh->indices);
		assert(mesh->positions);
		mesh_light_pieces(mesh, mesh_idx, mat->image_emissive, clip, &pieces, &num_lights, &alloc);
	}
	if (num_lights == 0)
	{
		Z_Free(pieces);
		return;
	}

	// the model's own block (model_t.light_mem), the skeletal vertexes after the polys
	{
		const size_t poly_bytes = sizeof(light_poly_t) * num_lights * frames;
		const size_t vert_bytes = skeletal ? sizeof(uint32_t) * 3 * num_lights : 0;
		byte *mem = Z_Mallocz(poly_bytes + vert_bytes);
		model->light_mem = mem;
		model->light_polys = (light_poly_t *)mem;
		model->light_poly_verts = skeletal ? (uint32_t *)(mem + poly_bytes) : NULL;
	}
	model->num_light_polys = num_lights;

	int n = 0;
	for (int frame = 0; frame < frames; frame++)
		for (int i = 0; i < num_lights; i++, n++)
		{
			const maliasmesh_t* mesh = model->meshes + pieces[i].mesh;
			make_model_light_poly(model, mesh, pieces + i, frame, mesh->materials[0], model->light_polys + n,
				model->light_poly_verts ? model->light_poly_verts + (size_t)n * 3 : NULL);
		}
	Z_Free(pieces);
}

// every loaded model's light polys made again (pt_light_model_clip changed)
static void models_relight_all(void)
{
	for (int i = 0; i < r_numModels; i++)
	{
		model_t* model = r_models + i;
		if (model->type != MOD_ALIAS || !model->meshes)
			continue;
		MOD_FreeSwapLights(model);
		if (model->light_polys && model->light_polys != (light_poly_t *)model->light_mem)
			continue;   // q3deform.c's
		if (model->light_mem)
			Z_Free(model->light_mem);
		model->light_mem = NULL;
		model->light_polys = NULL;
		model->light_poly_verts = NULL;
		model->num_light_polys = 0;
		extract_model_lights(model);
	}
}

/* 'mat is_light' (or a new glow) on a material: its loaded models' light polys
   made again. They were made once, as each model loaded, so a light turned on
   by hand never reached a model already in the map - the map reload the
   command does keeps its models (Matt, 2026-11-28: "I tried to change it to 1
   but my setting never takes"). Not a model whose light polys q3deform.c
   keeps itself. Between frames only: this frame's lights are copies. How
   many models were redone. */
int vkpt_models_relight(const pbr_material_t* mat)
{
	int count = 0;
	for (int i = 0; i < r_numModels; i++)
	{
		model_t* model = r_models + i;
		if (model->type != MOD_ALIAS || !model->meshes)
			continue;

		// a skin's light polys from it (vkpt_model_swap_lights): made again as next drawn
		for (model_swap_lights_t **link = &model->swap_lights; *link; )
		{
			model_swap_lights_t *set = *link;
			if (set->material != mat)
			{
				link = &set->next;
				continue;
			}
			*link = set->next;
			Z_Free(set);
			count++;
		}

		bool uses = false;
		for (int m = 0; m < model->nummeshes && !uses; m++)
			for (int s = 0; s < model->meshes[m].numskins && !uses; s++)
				uses = model->meshes[m].materials[s] == mat;
		if (!uses)
			continue;
		if (model->light_polys && model->light_polys != (light_poly_t *)model->light_mem)
			continue;   // q3deform.c's
		if (model->light_mem)
			Z_Free(model->light_mem);
		model->light_mem = NULL;
		model->light_polys = NULL;
		model->light_poly_verts = NULL;
		model->num_light_polys = 0;
		extract_model_lights(model);
		count++;
	}
	return count;
}

/* SKIN-SWAPPED LIGHTS. A Doom 3 skin swaps another material onto a mesh as the
   entity draws (MAT_Remapped): commoutside's moveable_diamondbox_sm crates are
   diamondbox_sm.lwo worn as skins/diamondbox_sm_dirt. A model makes its light
   polys from its own materials as it loads (extract_model_lights), and
   diamondbox_sm is no light - so 'mat is_light 1' on diamondbox_sm_dirt gave
   the crates none, while the bounce rays that met their glowing lamp stopped
   counting its glow (a light's glow is its light polys' to give:
   indirect_lighting.rgen is_analytic_light). The floor under them went dark
   (Matt, 2026-12-09). The light polys of mesh (mesh_idx) worn as (mat), made
   from mat's own emissive map as extract_model_lights makes a model's - once
   for each mesh and material, kept on the model (model_t.swap_lights) until it
   is freed or the material changes (vkpt_models_relight), or mat's emissive
   map is another. NULL: none glow. */
const model_swap_lights_t *vkpt_model_swap_lights(model_t *model, int mesh_idx, const pbr_material_t *mat)
{
	if (!model || model->type != MOD_ALIAS || !model->meshes || mesh_idx < 0 || mesh_idx >= model->nummeshes || !mat)
		return NULL;

	for (model_swap_lights_t **link = &model->swap_lights; *link; link = &(*link)->next)
	{
		model_swap_lights_t *set = *link;
		if (set->mesh != mesh_idx || set->material != mat)
			continue;
		if (set->image == mat->image_emissive)
			return set->num_light_polys ? set : NULL;
		*link = set->next;  // its map is another now: made again below
		Z_Free(set);
		break;
	}

	const maliasmesh_t *mesh = model->meshes + mesh_idx;
	const image_t *img = mat->image_emissive;
	const bool skeletal = model->iqmData && model->iqmData->blend_weights && model->iqmData->blend_indices
		&& model->iqmData->positions;
	const int frames = model->iqmData ? 1 : max(model->numframes, 1);
	const bool usable = img && mesh->indices && mesh->positions && mesh->numtris > 0
		&& !(model->iqmData && !skeletal && model->numframes > 1);

	model_light_piece_t *pieces = NULL;
	int num = 0, alloc = 0;
	if (usable)
		mesh_light_pieces(mesh, mesh_idx, img, !skeletal && light_model_clip(), &pieces, &num, &alloc);

	// one block: the set, its polys (a set per frame), the skeletal vertexes
	const size_t poly_bytes = sizeof(light_poly_t) * num * frames;
	const size_t vert_bytes = skeletal ? sizeof(uint32_t) * 3 * num : 0;
	model_swap_lights_t *set = Z_Mallocz(sizeof(*set) + poly_bytes + vert_bytes);
	set->material = mat;
	set->image = img;
	set->mesh = mesh_idx;
	set->num_light_polys = num;
	if (num)
	{
		set->light_polys = (light_poly_t *)(set + 1);
		set->light_poly_verts = skeletal ? (uint32_t *)((byte *)set->light_polys + poly_bytes) : NULL;
		int n = 0;
		for (int frame = 0; frame < frames; frame++)
			for (int i = 0; i < num; i++, n++)
				make_model_light_poly(model, mesh, pieces + i, frame, mat, set->light_polys + n,
					set->light_poly_verts ? set->light_poly_verts + (size_t)n * 3 : NULL);
	}
	Z_Free(pieces);

	set->next = model->swap_lights;
	model->swap_lights = set;
	Com_DPrintf("%s mesh %d worn as %s: %d light poly(s)\n", model->name, mesh_idx, mat->name, num);
	return num ? set : NULL;
}

/*
PHONG SHADING FOR ALIAS MODELS - RECONSTRUCTING THE VERTEX NORMALS.

The path tracer already interpolates vertex normals barycentrically at every
hit (primary_rays.rgen, indirect_lighting.rgen and reflect_refract.rgen all do
normalize(triangle.normals * bary)), so smooth shading is not something the
renderer lacks - it is something the model files do not always feed it.

.MD2 is the reason this exists.  It does not store a normal; it stores ONE
BYTE per vertex per frame, an index into the 162-entry `bytedirs` table (see
NUMVERTEXNORMALS in inc/common/math.h).  162 directions over a sphere is an
average spacing of about 16 degrees, so every vertex across a gently curved
surface - a head, a shoulder, a barrel - snaps to the SAME table entry as its
neighbours.  The interpolation then has nothing to interpolate: the normal is
constant over a patch of triangles and steps 16 degrees at the patch border.
That is the faceted look, and it is why turning this off restores it exactly.

ONLY .MD2 COMES THROUGH HERE (2026-10-26).  It used to run on .md3, .md5 and
.iqm as well, and did harm on every one of them:
  - .md3 stores an authored normal to about 1.4 degrees, but rebuilds it here
    from positions rounded to 1/64 unit, separately for every frame.  On the
    first-person rocket launcher (tris.md3, 3900 verts) the rebuilt normals
    jumped up to 63 degrees between consecutive idle frames where the file's
    move at most 5.6, 71% of the rocket vertices by more than 10 - the glossy
    rockets visibly throbbed as the gun animated.  Every weapon .md3 also
    landed 20-35 degrees away from its authored normals on average (the weld
    caveat below).
  - .md5 normals are already smooth: model_md5.c accumulates them across
    every face and welds the UV-seam copies (MD5_WeldSeamNormals), which is
    the remaster's look.  This pass re-cut creases into them - the line over
    the top of the soldier's helmet.
  - .iqm carries its own authored normals, the same case as .md3.
What still looked faceted on .md5 models with this off was never their
normals: it was shadow rays leaving the flat triangles, see
terminator_offset_position in path_tracer_rgen.h.

Known caveat for .md2: the crease test below is made per CORNER, but the sum
is per WELDED position, so the copies on the two sides of a hard edge share
one sum and edges up to about 120 degrees are averaged anyway.  Left as it
is, because fixing it changes how every .md2 looks.

So this pass does not add an interpolation scheme; it reconstructs the normal
each vertex was rounded from, as the usual angle-weighted average of the
adjacent face normals.  Three details make it safe on 1997 content:

  - VERTICES ARE WELDED BY POSITION, not by index.  Every one of these loaders
    splits a vertex where two triangles give it different texture coordinates,
    so a UV seam running over the top of a head arrives here as two coincident
    vertices.  Averaging per index would leave a lit seam along every one of
    them.  The split copies are bit-identical in position, so an exact-bit hash
    welds them and nothing else.  (model_md5.c already does this for its own
    derived normals - see MD5_WeldSeamNormals - which is where the problem was
    first found, on the rerelease soldier's helmet.)

  - THE FACE NORMAL'S SIGN IS DERIVED, NOT ASSUMED.  The loaders do not all
    reverse their index order the same way, so cross(e0, e1) does not point
    the same way for all of them.  Taking the sign from the authored normals
    of the corners makes this independent of the loader.

  - THE AUTHORED NORMAL IS A SMOOTHING GROUP HINT, and it is respected.  A face
    whose normal is more than pt_model_smooth_angle away from the normal stored
    at that corner belongs to a different surface and is left out of the
    average, and if the reconstruction ends up outside that cone anyway the
    authored normal is kept.  Hard edges - a gun's barrel meeting its receiver,
    the corners of a crate - survive.  This also gives the right answer for the
    models whose normals are all the same byte (the players/w_*.md2 held
    weapons), where MOD_LoadMD2_RTX substitutes flat face normals: the hint is
    then the face normal itself and the cone test becomes the classic crease
    angle.

The work is per frame because .md2 quantises each frame's positions
independently, so a pose's normals have to come from that pose's geometry.
*/
static inline uint32_t hash_vertex_position(const vec3_t p)
{
	uint32_t bits[3];
	memcpy(bits, p, sizeof(bits));

	// Zero and negative zero compare equal as floats but not as bits, and a
	// .md2's frame translation happily produces both.
	for (int i = 0; i < 3; i++)
		if (bits[i] == 0x80000000u)
			bits[i] = 0;

	return bits[0] * 73856093u ^ bits[1] * 19349663u ^ bits[2] * 83492791u;
}

static void smooth_model_normals(model_t* model)
{
	// Read here rather than cached, because the normals are baked into the
	// vertex buffer and so a change can only be applied by reloading the
	// models.  CVAR_FILES is what makes that happen by itself - it is the
	// same flag cl_md5_models uses to swap the .md2s for .md5s live.
	if (!Cvar_Get("pt_model_smooth_normals", "1", CVAR_ARCHIVE | CVAR_FILES)->integer)
		return;

	const float crease_degrees = Cvar_Get("pt_model_smooth_angle", "60", CVAR_ARCHIVE | CVAR_FILES)->value;
	const float min_cos = cosf((float)DEG2RAD(max(1.f, min(179.f, crease_degrees))));

	for (int mesh_idx = 0; mesh_idx < model->nummeshes; mesh_idx++)
	{
		maliasmesh_t* mesh = model->meshes + mesh_idx;

		if (!mesh->positions || !mesh->normals || !mesh->indices)
			continue;
		if (mesh->numverts <= 0 || mesh->numtris <= 0)
			continue;

		size_t table_size = 16;
		while (table_size < (size_t)mesh->numverts * 2)
			table_size *= 2;

		int* table = malloc(table_size * sizeof(int));
		int* chain = malloc(mesh->numverts * sizeof(int));
		int* weld  = malloc(mesh->numverts * sizeof(int));
		vec3_t* accum = malloc(mesh->numverts * sizeof(vec3_t));

		if (!table || !chain || !weld || !accum)
		{
			free(table); free(chain); free(weld); free(accum);
			return;
		}

		for (int frame = 0; frame < model->numframes; frame++)
		{
			vec3_t* positions = mesh->positions + (size_t)frame * mesh->numverts;
			vec3_t* normals   = mesh->normals   + (size_t)frame * mesh->numverts;

			for (size_t i = 0; i < table_size; i++)
				table[i] = -1;

			memset(accum, 0, mesh->numverts * sizeof(vec3_t));

			// Weld the UV-seam duplicates back together for shading purposes only.
			for (int v = 0; v < mesh->numverts; v++)
			{
				uint32_t bucket = hash_vertex_position(positions[v]) & (uint32_t)(table_size - 1);
				int rep = v;

				for (int j = table[bucket]; j >= 0; j = chain[j])
				{
					if (positions[j][0] == positions[v][0] &&
						positions[j][1] == positions[v][1] &&
						positions[j][2] == positions[v][2])
					{
						rep = weld[j];
						break;
					}
				}

				chain[v] = table[bucket];
				table[bucket] = v;
				weld[v] = rep;
			}

			for (int tri = 0; tri < mesh->numtris; tri++)
			{
				const int idx[3] = {
					mesh->indices[tri * 3 + 0],
					mesh->indices[tri * 3 + 1],
					mesh->indices[tri * 3 + 2] };

				if (idx[0] < 0 || idx[0] >= mesh->numverts ||
					idx[1] < 0 || idx[1] >= mesh->numverts ||
					idx[2] < 0 || idx[2] >= mesh->numverts)
					continue;

				vec3_t e0, e1, face;
				VectorSubtract(positions[idx[1]], positions[idx[0]], e0);
				VectorSubtract(positions[idx[2]], positions[idx[0]], e1);
				CrossProduct(e0, e1, face);

				if (VectorNormalize(face) == 0.f)
					continue; // degenerate, as the tangent pass also skips

				float authored = DotProduct(face, normals[idx[0]])
				               + DotProduct(face, normals[idx[1]])
				               + DotProduct(face, normals[idx[2]]);

				if (authored < 0.f)
					VectorInverse(face);

				for (int c = 0; c < 3; c++)
				{
					int iv = idx[c];

					// Outside this corner's smoothing group - a hard edge.
					if (DotProduct(face, normals[iv]) < min_cos)
						continue;

					vec3_t a, b;
					VectorSubtract(positions[idx[(c + 1) % 3]], positions[iv], a);
					VectorSubtract(positions[idx[(c + 2) % 3]], positions[iv], b);

					if (VectorNormalize(a) == 0.f || VectorNormalize(b) == 0.f)
						continue;

					// Weight by the corner angle, so a fan of slivers does not
					// outvote the one large triangle that shares the vertex.
					float angle = acosf(max(-1.f, min(1.f, (float)DotProduct(a, b))));

					VectorMA(accum[weld[iv]], angle, face, accum[weld[iv]]);
				}
			}

			for (int v = 0; v < mesh->numverts; v++)
			{
				vec3_t n;
				VectorCopy(accum[weld[v]], n);

				if (VectorNormalize(n) == 0.f)
					continue; // nothing accumulated - keep what the file said

				if (DotProduct(n, normals[v]) < min_cos)
					continue; // the reconstruction disagrees with the file; trust the file

				VectorCopy(n, normals[v]);
			}
		}

		free(table);
		free(chain);
		free(weld);
		free(accum);
	}
}

/* TANGENTS ACROSS SPLIT VERTICES.

   Quake III's exporters split a vertex wherever the mesh was cut into
   pieces, even when the pieces' UVs carry straight on across the cut: the
   two copies share position and normal, and their UVs differ only by
   exporter jitter (under a texel of the 256 skin). Each copy summed only
   its own side's triangles, so the tangent frame jumped across the cut while
   the normal map was continuous: a lit line along every such cut. Matt's
   Doom player (11-18): 131 such cuts, most on the arms, median 45 deg
   between the two sides' tangents, 14 deg median break in the shaded normal.

   So copies that agree in frame 0 on position, normal, UV handedness and UV
   (within TANGENT_WELD_UV_EPS) share one tangent: the sum of both sides'.
   A real UV cut (islands apart in the texture), or a mirror line (opposite
   handedness), keeps its own. md3 only: the md5 _n maps were seam-fixed
   against the per-copy tangents (see normfix, 11-10). */
#define TANGENT_WELD_UV_EPS (1.f / 256.f)

static int *tangent_weld_roots(const maliasmesh_t *mesh)
{
	const int nv = mesh->numverts;
	float *vsign = Z_Mallocz(nv * sizeof(float));
	int *root = Z_Malloc(nv * sizeof(int));
	int welded = 0;

	// UV handedness of each vertex, the same test get_material() makes per triangle
	for (int tri = 0; tri < mesh->numtris; tri++)
	{
		const int *ix = mesh->indices + tri * 3;
		const float *pA = mesh->positions[ix[0]], *pB = mesh->positions[ix[1]], *pC = mesh->positions[ix[2]];
		const float *tA = mesh->tex_coords[ix[0]], *tB = mesh->tex_coords[ix[1]], *tC = mesh->tex_coords[ix[2]];
		vec3_t dP0, dP1, face, nsum;
		VectorSubtract(pB, pA, dP0);
		VectorSubtract(pC, pA, dP1);
		CrossProduct(dP0, dP1, face);
		VectorAdd(mesh->normals[ix[0]], mesh->normals[ix[1]], nsum);
		VectorAdd(nsum, mesh->normals[ix[2]], nsum);
		float uv_winding = (tB[0] - tA[0]) * (tC[1] - tA[1]) - (tC[0] - tA[0]) * (tB[1] - tA[1]);
		float s = uv_winding * DotProduct(face, nsum);
		if (s == 0.f)
			continue;
		for (int k = 0; k < 3; k++)
			vsign[ix[k]] += s > 0.f ? 1.f : -1.f;
	}

	for (int v = 0; v < nv; v++)
	{
		root[v] = v;
		if (vsign[v] == 0.f)
			continue;
		for (int u = 0; u < v; u++)
		{
			if (root[u] != u || (vsign[u] > 0.f) != (vsign[v] > 0.f))
				continue;
			if (!VectorCompare(mesh->positions[u], mesh->positions[v]) ||
				!VectorCompare(mesh->normals[u], mesh->normals[v]))
				continue;
			if (fabsf(mesh->tex_coords[u][0] - mesh->tex_coords[v][0]) > TANGENT_WELD_UV_EPS ||
				fabsf(mesh->tex_coords[u][1] - mesh->tex_coords[v][1]) > TANGENT_WELD_UV_EPS)
				continue;
			root[v] = u;
			welded++;
			break;
		}
	}

	Z_Free(vsign);
	if (!welded)
	{
		Z_Free(root);
		return NULL;
	}
	return root;
}

static void compute_missing_model_tangents_ex(model_t* model, bool weld_split_vertices)
{
	for (int mesh_idx = 0; mesh_idx < model->nummeshes; mesh_idx++)
	{
		maliasmesh_t* mesh = model->meshes + mesh_idx;

		if (mesh->tangents)
			continue;

		size_t tangent_size = mesh->numverts * model->numframes * sizeof(vec3_t);

		mesh->tangents = MOD_Malloc(tangent_size);

		memset(mesh->tangents, 0, tangent_size);

		int *weld_root = weld_split_vertices ? tangent_weld_roots(mesh) : NULL;

		int handedness = 0;

		for (int frame = 0; frame < model->numframes; frame++)
		{
			int voffset = frame * mesh->numverts;

			for (int tri = 0; tri < mesh->numtris; tri++)
			{
				int iA = mesh->indices[tri * 3 + 0] + voffset;
				int iB = mesh->indices[tri * 3 + 1] + voffset;
				int iC = mesh->indices[tri * 3 + 2] + voffset;

				const vec3_t* pA = mesh->positions + iA;
				const vec3_t* pB = mesh->positions + iB;
				const vec3_t* pC = mesh->positions + iC;

				const vec2_t* tA = mesh->tex_coords + iA;
				const vec2_t* tB = mesh->tex_coords + iB;
				const vec2_t* tC = mesh->tex_coords + iC;

				vec3_t dP0, dP1;
				VectorSubtract(*pB, *pA, dP0);
				VectorSubtract(*pC, *pA, dP1);

				vec2_t dt0, dt1;
				Vector2Subtract(*tB, *tA, dt0);
				Vector2Subtract(*tC, *tA, dt1);

				float inv_r = dt0[0] * dt1[1] - dt1[0] * dt0[1];

				if (inv_r == 0.f)
					continue;

				float r = 1.f / inv_r;

				vec3_t tangent = {
					(dt1[1] * dP0[0] - dt0[1] * dP1[0]) * r,
					(dt1[1] * dP0[1] - dt0[1] * dP1[1]) * r,
					(dt1[1] * dP0[2] - dt0[1] * dP1[2]) * r };

				VectorNormalize(tangent);

				vec3_t* tangentA = mesh->tangents + iA;
				vec3_t* tangentB = mesh->tangents + iB;
				vec3_t* tangentC = mesh->tangents + iC;

				VectorAdd(*tangentA, tangent, *tangentA);
				VectorAdd(*tangentB, tangent, *tangentB);
				VectorAdd(*tangentC, tangent, *tangentC);

				if (handedness == 0)
				{
					vec3_t bitangent = {
						(dt0[0] * dP1[0] - dt1[0] * dP0[0]) * r,
						(dt0[0] * dP1[1] - dt1[0] * dP0[1]) * r,
						(dt0[0] * dP1[2] - dt1[0] * dP0[2]) * r };

					VectorNormalize(bitangent);

					const vec3_t* normal = mesh->normals + iA;

					vec3_t cross;
					CrossProduct(*normal, tangent, cross);

					float dot = DotProduct(cross, bitangent);

					if (dot < 0.f)
						handedness = -1;
					else if (dot > 0.f)
						handedness = 1;
				}
			}
		}

		if (weld_root)
		{
			// per frame, and only while the copies still coincide in that frame
			for (int frame = 0; frame < model->numframes; frame++)
			{
				int voffset = frame * mesh->numverts;

				for (int pass = 0; pass < 2; pass++)
				{
					for (int v = 0; v < mesh->numverts; v++)
					{
						int r = weld_root[v];
						if (r == v)
							continue;
						if (!VectorCompare(mesh->positions[r + voffset], mesh->positions[v + voffset]) ||
							!VectorCompare(mesh->normals[r + voffset], mesh->normals[v + voffset]))
							continue;
						if (pass == 0)
							VectorAdd(mesh->tangents[r + voffset], mesh->tangents[v + voffset], mesh->tangents[r + voffset]);
						else
							VectorCopy(mesh->tangents[r + voffset], mesh->tangents[v + voffset]);
					}
				}
			}
			Z_Free(weld_root);
		}

		for (int vtx = 0; vtx < mesh->numverts * model->numframes; vtx++)
		{
			vec3_t* tangent = mesh->tangents + vtx;

			VectorNormalize(*tangent);
		}

		// Kept for the material flag in the vertex buffer, but the path tracer
		// no longer reads it: one bool cannot describe a mesh with mirrored UV
		// islands, so get_material() in path_tracer_rgen.h now derives the
		// bitangent sign per triangle from the UV winding.
		mesh->handedness = (handedness < 0);
	}
}

static void compute_missing_model_tangents(model_t* model)
{
	compute_missing_model_tangents_ex(model, false);
}

int MOD_LoadMD2_RTX(model_t *model, const void *rawdata, size_t length, const char* mod_name)
{
	dmd2header_t    header;
	dmd2frame_t     *src_frame;
	dmd2trivertx_t  *src_vert;
	dmd2triangle_t  *src_tri;
	dmd2stvert_t    *src_tc;
	char            *src_skin;
	maliasframe_t   *dst_frame;
	maliasmesh_t    *dst_mesh;
	int             val;
	uint16_t*        remap = (uint16_t*)malloc(TESS_MAX_INDICES * sizeof(uint16_t)); 
	uint16_t*       vertIndices = (uint16_t*)malloc(TESS_MAX_INDICES * sizeof(uint16_t));
	uint16_t*        tcIndices = (uint16_t*)malloc(TESS_MAX_INDICES * sizeof(uint16_t));
	uint16_t*        finalIndices = (uint16_t*)malloc(TESS_MAX_INDICES * sizeof(uint16_t));
	int             numverts, numindices;
	char            skinname[MAX_QPATH];
	vec_t           scale_s, scale_t;
	vec3_t          mins, maxs;
	int             ret;

	if (length < sizeof(header)) {
		return Q_ERR_FILE_TOO_SMALL;
	}

	// byte swap the header
	LittleBlock(&header, rawdata, sizeof(header));

	// validate the header
	ret = MOD_ValidateMD2(&header, length);
	if (ret) {
		if (ret == Q_ERR_TOO_FEW) {
			// empty models draw nothing
			model->type = MOD_EMPTY;
			return Q_ERR_SUCCESS;
		}
		return ret;
	}

	// load all triangle indices
	numindices = 0;
	src_tri = (dmd2triangle_t *)((byte *)rawdata + header.ofs_tris);
	for (int i = 0; i < header.num_tris; i++) {
		int good = 1;
		for (int j = 0; j < 3; j++) {
			uint16_t idx_xyz = LittleShort(src_tri->index_xyz[j]);
			uint16_t idx_st = LittleShort(src_tri->index_st[j]);

			// some broken models have 0xFFFF indices
			if (idx_xyz >= header.num_xyz || idx_st >= header.num_st) {
				good = 0;
				break;
			}

			vertIndices[numindices + j] = idx_xyz;
			tcIndices[numindices + j] = idx_st;
		}
		if (good) {
			// only count good triangles
			numindices += 3;
		}
		src_tri++;
	}

	if (numindices < 3) {
		return Q_ERR_TOO_FEW;
	}

	bool all_normals_same = true;
	int same_normal = -1;

	src_frame = (dmd2frame_t *)((byte *)rawdata + header.ofs_frames);
	for (int i = 0; i < numindices; i++)
	{
		int v = vertIndices[i];
		int normal = src_frame->verts[v].lightnormalindex;

		// detect if the model has broken normals - they are all the same in that case
		// it happens with players/w_<weapon>.md2 models for example
		if (same_normal < 0)
			same_normal = normal;
		else if (normal != same_normal)
			all_normals_same = false;
	}

	for (int i = 0; i < numindices; i++) {
		remap[i] = 0xFFFF;
	}

	// remap all triangle indices
	numverts = 0;
	src_tc = (dmd2stvert_t *)((byte *)rawdata + header.ofs_st);
	for (int i = 0; i < numindices; i++) {
		if (remap[i] != 0xFFFF) {
			continue; // already remapped
		}

		// only dedup vertices if we're not regenerating normals
		if (!all_normals_same)
		{
			for (int j = i + 1; j < numindices; j++) {
				if (vertIndices[i] == vertIndices[j] &&
					(src_tc[tcIndices[i]].s == src_tc[tcIndices[j]].s &&
						src_tc[tcIndices[i]].t == src_tc[tcIndices[j]].t)) {
					// duplicate vertex
					remap[j] = i;
					finalIndices[j] = numverts;
				}
			}
		}

		// new vertex
		remap[i] = i;
		finalIndices[i] = numverts++;
	}

	Hunk_Begin(&model->hunk, 50u<<20);
	model->type = MOD_ALIAS;
	model->nummeshes = 1;
	model->numframes = header.num_frames;
	CHECK(model->meshes = MOD_Malloc(sizeof(maliasmesh_t)));
	CHECK(model->frames = MOD_Malloc(header.num_frames * sizeof(maliasframe_t)));

	dst_mesh = model->meshes;
	dst_mesh->numtris    = numindices / 3;
	dst_mesh->numindices = numindices;
	dst_mesh->numverts   = numverts;
	dst_mesh->numskins   = header.num_skins;
	CHECK(dst_mesh->positions  = MOD_Malloc(numverts   * header.num_frames * sizeof(vec3_t)));
	CHECK(dst_mesh->normals    = MOD_Malloc(numverts   * header.num_frames * sizeof(vec3_t)));
	CHECK(dst_mesh->tex_coords = MOD_Malloc(numverts   * header.num_frames * sizeof(vec2_t)));
    CHECK(dst_mesh->indices    = MOD_Malloc(numindices * sizeof(int)));

	if (dst_mesh->numtris != header.num_tris) {
		Com_DPrintf("%s has %d bad triangles\n", model->name, header.num_tris - dst_mesh->numtris);
	}

	// store final triangle indices
	for (int i = 0; i < numindices; i++) {
		dst_mesh->indices[i] = finalIndices[i];
	}

	// load all skins
	src_skin = (char *)rawdata + header.ofs_skins;
	for (int i = 0; i < header.num_skins; i++) {
		if (!Q_memccpy(skinname, src_skin, 0, sizeof(skinname))) {
			ret = Q_ERR_STRING_TRUNCATED;
			goto fail;
		}
		FS_NormalizePath(skinname);

		pbr_material_t * mat = MAT_Find(skinname, IT_SKIN, IF_NONE);
		
		dst_mesh->materials[i] = mat;

        src_skin += MD2_MAX_SKINNAME;
	}

	// load all tcoords
	src_tc = (dmd2stvert_t *)((byte *)rawdata + header.ofs_st);
	scale_s = 1.0f / header.skinwidth;
	scale_t = 1.0f / header.skinheight;

	// load all frames
	src_frame = (dmd2frame_t *)((byte *)rawdata + header.ofs_frames);
	dst_frame = model->frames;
	for (int j = 0; j < header.num_frames; j++) {
		LittleVector(src_frame->scale, dst_frame->scale);
		LittleVector(src_frame->translate, dst_frame->translate);

		// load frame vertices
		ClearBounds(mins, maxs);

		for (int i = 0; i < numindices; i++) {
			if (remap[i] != i) {
				continue;
			}
			src_vert = &src_frame->verts[vertIndices[i]];
			vec3_t *dst_pos = &dst_mesh->positions [j * numverts + finalIndices[i]];
			vec3_t *dst_nrm = &dst_mesh->normals   [j * numverts + finalIndices[i]];
			vec2_t *dst_tc  = &dst_mesh->tex_coords[j * numverts + finalIndices[i]];

			(*dst_tc)[0] = scale_s * src_tc[tcIndices[i]].s;
			(*dst_tc)[1] = scale_t * src_tc[tcIndices[i]].t;

			(*dst_pos)[0] = src_vert->v[0] * dst_frame->scale[0] + dst_frame->translate[0];
			(*dst_pos)[1] = src_vert->v[1] * dst_frame->scale[1] + dst_frame->translate[1];
			(*dst_pos)[2] = src_vert->v[2] * dst_frame->scale[2] + dst_frame->translate[2];

			(*dst_nrm)[0] = 0.0f;
			(*dst_nrm)[1] = 0.0f;
			(*dst_nrm)[2] = 0.0f;

			val = src_vert->lightnormalindex;

			if (val < NUMVERTEXNORMALS) {
				(*dst_nrm)[0] = bytedirs[val][0];
				(*dst_nrm)[1] = bytedirs[val][1];
				(*dst_nrm)[2] = bytedirs[val][2];
			}

			for (int k = 0; k < 3; k++) {
				val = (*dst_pos)[k];
				if (val < mins[k])
					mins[k] = val;
				if (val > maxs[k])
					maxs[k] = val;
			}
		}

		// if all normals are the same, rebuild them as flat triangle normals
		if (all_normals_same)
		{
			for (int tri = 0; tri < numindices / 3; tri++)
			{
				int i0 = j * numverts + finalIndices[tri * 3 + 0];
				int i1 = j * numverts + finalIndices[tri * 3 + 1];
				int i2 = j * numverts + finalIndices[tri * 3 + 2];

				vec3_t *p0 = &dst_mesh->positions[i0];
				vec3_t *p1 = &dst_mesh->positions[i1];
				vec3_t *p2 = &dst_mesh->positions[i2];

				vec3_t e1, e2, n;
				VectorSubtract(*p1, *p0, e1);
				VectorSubtract(*p2, *p0, e2);
				CrossProduct(e2, e1, n);
				VectorNormalize(n);

				VectorCopy(n, dst_mesh->normals[i0]);
				VectorCopy(n, dst_mesh->normals[i1]);
				VectorCopy(n, dst_mesh->normals[i2]);
			}
		}

		VectorVectorScale(mins, dst_frame->scale, mins);
		VectorVectorScale(maxs, dst_frame->scale, maxs);

		dst_frame->radius = RadiusFromBounds(mins, maxs);

		VectorAdd(mins, dst_frame->translate, dst_frame->bounds[0]);
		VectorAdd(maxs, dst_frame->translate, dst_frame->bounds[1]);

		src_frame = (dmd2frame_t *)((byte *)src_frame + header.framesize);
		dst_frame++;
	}

	// fix winding order
	for (int i = 0; i < dst_mesh->numindices; i += 3) {
		int tmp = dst_mesh->indices[i + 1];
		dst_mesh->indices[i + 1] = dst_mesh->indices[i + 2];
		dst_mesh->indices[i + 2] = tmp;
	}

	smooth_model_normals(model);

	compute_missing_model_tangents(model);

	extract_model_lights(model);

	Hunk_End(&model->hunk);
	return Q_ERR_SUCCESS;

fail:
	Hunk_Free(&model->hunk);
	return ret;
}

#if USE_MD3

#define TAB_SIN(x) qvk.sintab[(x) & 255]
#define TAB_COS(x) qvk.sintab[((x) + 64) & 255]

static int MOD_LoadMD3Mesh(model_t *model, maliasmesh_t *mesh,
		const byte *rawdata, size_t length, size_t *offset_p)
{
	dmd3mesh_t      header;
	size_t          end;
	dmd3vertex_t    *src_vert;
	dmd3coord_t     *src_tc;
	dmd3skin_t      *src_skin;
	uint32_t        *src_idx;
	vec3_t          *dst_vert;
	vec3_t          *dst_norm;
	vec2_t          *dst_tc;
	int  *dst_idx;
	char            skinname[MAX_QPATH];
	int             i, ret;

	if (length < sizeof(header))
		return Q_ERR_BAD_EXTENT;

	// byte swap the header
	LittleBlock(&header, rawdata, sizeof(header));

	if (header.meshsize < sizeof(header) || header.meshsize > length)
		return Q_ERR_BAD_EXTENT;
	if (header.meshsize % q_alignof(dmd3mesh_t))
		return Q_ERR_BAD_ALIGN;
	if (header.num_verts < 3)
		return Q_ERR_TOO_FEW;
	if (header.num_verts > TESS_MAX_VERTICES)
		return Q_ERR_TOO_MANY;
	if (header.num_tris < 1)
		return Q_ERR_TOO_FEW;
	if (header.num_tris > TESS_MAX_INDICES / 3)
		return Q_ERR_TOO_MANY;
	if (header.num_skins > MAX_ALIAS_SKINS)
		return Q_ERR_TOO_MANY;
	end = header.ofs_skins + header.num_skins * sizeof(dmd3skin_t);
	if (end < header.ofs_skins || end > length)
		return Q_ERR_BAD_EXTENT;
	if (header.ofs_skins % q_alignof(dmd3skin_t))
		return Q_ERR_BAD_ALIGN;
	end = header.ofs_verts + header.num_verts * model->numframes * sizeof(dmd3vertex_t);
	if (end < header.ofs_verts || end > length)
		return Q_ERR_BAD_EXTENT;
	if (header.ofs_verts % q_alignof(dmd3vertex_t))
		return Q_ERR_BAD_ALIGN;
	end = header.ofs_tcs + header.num_verts * sizeof(dmd3coord_t);
	if (end < header.ofs_tcs || end > length)
		return Q_ERR_BAD_EXTENT;
	if (header.ofs_tcs % q_alignof(dmd3coord_t))
		return Q_ERR_BAD_ALIGN;
	end = header.ofs_indexes + header.num_tris * 3 * sizeof(uint32_t);
	if (end < header.ofs_indexes || end > length)
		return Q_ERR_BAD_EXTENT;
	if (header.ofs_indexes & 3)
		return Q_ERR_BAD_ALIGN;

	mesh->numtris = header.num_tris;
	mesh->numindices = header.num_tris * 3;
	mesh->numverts = header.num_verts;
	mesh->numskins = header.num_skins;
	CHECK(mesh->positions = MOD_Malloc(header.num_verts * model->numframes * sizeof(vec3_t)));
	CHECK(mesh->normals = MOD_Malloc(header.num_verts * model->numframes * sizeof(vec3_t)));
	CHECK(mesh->tex_coords = MOD_Malloc(header.num_verts * model->numframes * sizeof(vec2_t)));
    CHECK(mesh->indices = MOD_Malloc(sizeof(int) * header.num_tris * 3));

	// load all skins
	src_skin = (dmd3skin_t *)(rawdata + header.ofs_skins);
	for (i = 0; i < header.num_skins; i++, src_skin++) {
		if (!Q_memccpy(skinname, src_skin->name, 0, sizeof(skinname)))
			return Q_ERR_STRING_TRUNCATED;
		FS_NormalizePath(skinname);

		pbr_material_t * mat = MAT_Find(skinname, IT_SKIN, IF_NONE);
		
		mesh->materials[i] = mat;
    }

	// load all vertices
	src_vert = (dmd3vertex_t *)(rawdata + header.ofs_verts);
	dst_vert = mesh->positions;
	dst_norm = mesh->normals;
    dst_tc = mesh->tex_coords;
    for (int frame = 0; frame < header.num_frames; frame++)
	{
		maliasframe_t *f = &model->frames[frame];
		src_tc = (dmd3coord_t *)(rawdata + header.ofs_tcs);

		for (i = 0; i < header.num_verts; i++) 
		{
			(*dst_vert)[0] = (float)(src_vert->point[0]) / 64.f;
			(*dst_vert)[1] = (float)(src_vert->point[1]) / 64.f;
			(*dst_vert)[2] = (float)(src_vert->point[2]) / 64.f;

			unsigned int lat = src_vert->norm[0];
			unsigned int lng = src_vert->norm[1];

			(*dst_norm)[0] = TAB_SIN(lat) * TAB_COS(lng);
			(*dst_norm)[1] = TAB_SIN(lat) * TAB_SIN(lng);
			(*dst_norm)[2] = TAB_COS(lat);

			VectorNormalize(*dst_norm);

			(*dst_tc)[0] = LittleFloat(src_tc->st[0]);
			(*dst_tc)[1] = LittleFloat(src_tc->st[1]);

			for (int k = 0; k < 3; k++) {
                f->bounds[0][k] = min(f->bounds[0][k], (*dst_vert)[k]);
                f->bounds[1][k] = max(f->bounds[1][k], (*dst_vert)[k]);
            }

			src_vert++; dst_vert++; dst_norm++;
			src_tc++; dst_tc++;
		}
	}


	// load all triangle indices
	src_idx = (uint32_t *)(rawdata + header.ofs_indexes);
	dst_idx = mesh->indices;
	for (i = 0; i < header.num_tris; i++) 
	{
		dst_idx[0] = LittleLong(src_idx[2]);
		dst_idx[1] = LittleLong(src_idx[1]);
		dst_idx[2] = LittleLong(src_idx[0]);

		if (dst_idx[0] >= header.num_verts)
			return Q_ERR_BAD_INDEX;

		src_idx += 3;
		dst_idx += 3;
	}
	
	*offset_p = header.meshsize;

	return Q_ERR_SUCCESS;

fail:
	return ret;
}

/* QUAKE III'S HEALTH SPHERES, MADE ROUND.

   Each is a ball of 128 triangles round the cross, which Quake III drew with
   an additive reflection map that hid the facets. Drawn as glass the facets
   show in the outline and in what is seen through it (Matt, q3dm0, 11-16).
   So it is fitted to the sphere it stands for - the centre of its box, the
   mean distance of its corners from that - split ROUND_SPHERE_LEVELS times,
   each triangle into four (128 -> 2048), and every corner put on the sphere
   with its normal straight out of it. Single-frame meshes only. */
#define ROUND_SPHERE_LEVELS 2

static bool md3_is_round_sphere(const char *mod_name)
{
	return mod_name && Q_stristr(mod_name, "powerups/health/") && Q_stristr(mod_name, "_sphere");
}

typedef struct {
	int a, b;       // the edge's corners, a < b; a = -1 for an empty slot
	int mid;        // the corner made at its middle
} sphere_edge_t;

static int sphere_edge_mid(sphere_edge_t *table, uint32_t mask, int a, int b,
                           vec3_t *pos, vec2_t *tc, int *num_verts)
{
	if (a > b) {
		int t = a; a = b; b = t;
	}

	uint32_t h = ((uint32_t)a * 2654435761u) ^ ((uint32_t)b * 40503u);
	for (uint32_t i = h & mask;; i = (i + 1) & mask) {
		sphere_edge_t *e = &table[i];
		if (e->a == a && e->b == b)
			return e->mid;
		if (e->a < 0) {
			int v = (*num_verts)++;
			VectorAdd(pos[a], pos[b], pos[v]);
			VectorScale(pos[v], 0.5f, pos[v]);
			tc[v][0] = 0.5f * (tc[a][0] + tc[b][0]);
			tc[v][1] = 0.5f * (tc[a][1] + tc[b][1]);
			e->a = a;
			e->b = b;
			e->mid = v;
			return v;
		}
	}
}

static void round_sphere_mesh(model_t *model, maliasmesh_t *mesh)
{
	if (model->numframes != 1 || mesh->numverts < 4 || mesh->numtris < 4)
		return;

	// the most corners and triangles there can be: every level adds at most
	// one corner per edge, three per triangle
	int max_verts = mesh->numverts, tris = mesh->numtris;
	for (int l = 0; l < ROUND_SPHERE_LEVELS; l++) {
		max_verts += 3 * tris;
		tris *= 4;
	}
	if (max_verts > TESS_MAX_VERTICES || tris * 3 > TESS_MAX_INDICES)
		return;

	vec3_t mins, maxs, centre;
	ClearBounds(mins, maxs);
	for (int v = 0; v < mesh->numverts; v++)
		AddPointToBounds(mesh->positions[v], mins, maxs);
	VectorAdd(mins, maxs, centre);
	VectorScale(centre, 0.5f, centre);

	float radius = 0.f;
	for (int v = 0; v < mesh->numverts; v++)
		radius += Distance(mesh->positions[v], centre);
	radius /= (float)mesh->numverts;
	if (radius <= 0.f)
		return;

	vec3_t *pos = MOD_Malloc(max_verts * sizeof(vec3_t));
	vec3_t *nrm = MOD_Malloc(max_verts * sizeof(vec3_t));
	vec2_t *tc = MOD_Malloc(max_verts * sizeof(vec2_t));
	int *idx = MOD_Malloc(tris * 3 * sizeof(int));
	int *src = Z_Malloc(tris * 3 * sizeof(int));
	int *dst = Z_Malloc(tris * 3 * sizeof(int));
	if (!pos || !nrm || !tc || !idx) {
		Z_Free(src);
		Z_Free(dst);
		return;
	}

	int num_verts = mesh->numverts, num_tris = mesh->numtris;
	memcpy(pos, mesh->positions, num_verts * sizeof(vec3_t));
	memcpy(tc, mesh->tex_coords, num_verts * sizeof(vec2_t));
	memcpy(src, mesh->indices, num_tris * 3 * sizeof(int));

	for (int l = 0; l < ROUND_SPHERE_LEVELS; l++) {
		// a table at least twice the edges (3 per triangle at most)
		uint32_t size = 1;
		while (size < (uint32_t)num_tris * 6)
			size <<= 1;
		sphere_edge_t *table = Z_Malloc(size * sizeof(*table));
		for (uint32_t i = 0; i < size; i++)
			table[i].a = table[i].b = -1;

		for (int t = 0; t < num_tris; t++) {
			const int i0 = src[t * 3 + 0], i1 = src[t * 3 + 1], i2 = src[t * 3 + 2];
			const int m01 = sphere_edge_mid(table, size - 1, i0, i1, pos, tc, &num_verts);
			const int m12 = sphere_edge_mid(table, size - 1, i1, i2, pos, tc, &num_verts);
			const int m20 = sphere_edge_mid(table, size - 1, i2, i0, pos, tc, &num_verts);
			int *out = dst + t * 12;

			// the corners keep their order, so the winding does too
			out[0] = i0;  out[1] = m01;  out[2] = m20;
			out[3] = m01; out[4] = i1;   out[5] = m12;
			out[6] = m20; out[7] = m12;  out[8] = i2;
			out[9] = m01; out[10] = m12; out[11] = m20;
		}
		Z_Free(table);

		num_tris *= 4;
		int *swap = src; src = dst; dst = swap;
	}

	for (int v = 0; v < num_verts; v++) {
		vec3_t d;
		VectorSubtract(pos[v], centre, d);
		if (VectorNormalize(d) <= 0.f)
			VectorSet(d, 0.f, 0.f, 1.f);
		VectorMA(centre, radius, d, pos[v]);
		VectorCopy(d, nrm[v]);
	}

	memcpy(idx, src, num_tris * 3 * sizeof(int));
	Z_Free(src);
	Z_Free(dst);

	mesh->positions = pos;
	mesh->normals = nrm;
	mesh->tex_coords = tc;
	mesh->indices = idx;
	mesh->numverts = num_verts;
	mesh->numtris = num_tris;
	mesh->numindices = num_tris * 3;
}

int MOD_LoadMD3_RTX(model_t *model, const void *rawdata, size_t length, const char* mod_name)
{
	dmd3header_t    header;
	size_t          end, offset, remaining;
	dmd3frame_t     *src_frame;
	maliasframe_t   *dst_frame;
	const byte      *src_mesh;
	int             i;
	int             ret;

	if (length < sizeof(header))
		return Q_ERR_FILE_TOO_SMALL;

	// byte swap the header
	LittleBlock(&header, rawdata, sizeof(header));

	if (header.ident != MD3_IDENT)
		return Q_ERR_UNKNOWN_FORMAT;
	if (header.version != MD3_VERSION)
		return Q_ERR_UNKNOWN_FORMAT;
	if (header.num_frames < 1)
		return Q_ERR_TOO_FEW;
	if (header.num_frames > MD3_MAX_FRAMES)
		return Q_ERR_TOO_MANY;
	end = header.ofs_frames + sizeof(dmd3frame_t) * header.num_frames;
	if (end < header.ofs_frames || end > length)
		return Q_ERR_BAD_EXTENT;
	if (header.ofs_frames % q_alignof(dmd3frame_t))
		return Q_ERR_BAD_ALIGN;
	if (header.num_meshes < 1)
		return Q_ERR_TOO_FEW;
	if (header.num_meshes > MD3_MAX_MESHES)
		return Q_ERR_TOO_MANY;
	if (header.ofs_meshes > length)
		return Q_ERR_BAD_EXTENT;
	if (header.ofs_meshes % q_alignof(dmd3mesh_t))
		return Q_ERR_BAD_ALIGN;

	Hunk_Begin(&model->hunk, 0x4000000);
	model->type = MOD_ALIAS;
	model->numframes = header.num_frames;
	model->nummeshes = header.num_meshes;
	CHECK(model->meshes = MOD_Malloc(sizeof(maliasmesh_t) * header.num_meshes));
	CHECK(model->frames = MOD_Malloc(sizeof(maliasframe_t) * header.num_frames));

	// load all frames
	src_frame = (dmd3frame_t *)((byte *)rawdata + header.ofs_frames);
	dst_frame = model->frames;
	for (i = 0; i < header.num_frames; i++) {
		LittleVector(src_frame->translate, dst_frame->translate);
		VectorSet(dst_frame->scale, MD3_XYZ_SCALE, MD3_XYZ_SCALE, MD3_XYZ_SCALE);

		ClearBounds(dst_frame->bounds[0], dst_frame->bounds[1]);

		src_frame++; dst_frame++;
	}

	// load all meshes
	src_mesh = (const byte *)rawdata + header.ofs_meshes;
	remaining = length - header.ofs_meshes;
	for (i = 0; i < header.num_meshes; i++) {
		ret = MOD_LoadMD3Mesh(model, &model->meshes[i], src_mesh, remaining, &offset);
		if (ret)
			goto fail;
		src_mesh += offset;
		remaining -= offset;
	}

	// Quake III's health spheres, made round - see round_sphere_mesh
	if (md3_is_round_sphere(mod_name) && model->numframes == 1) {
		maliasframe_t *f = &model->frames[0];

		ClearBounds(f->bounds[0], f->bounds[1]);
		for (i = 0; i < header.num_meshes; i++) {
			maliasmesh_t *mesh = &model->meshes[i];

			round_sphere_mesh(model, mesh);
			for (int v = 0; v < mesh->numverts; v++)
				AddPointToBounds(mesh->positions[v], f->bounds[0], f->bounds[1]);
		}
	}

    // calculate frame bounds. MOD_LoadMD3Mesh took them from vertices already
    // in world units (point / 64) and never moved by translate, so they are
    // final as they stand. They were scaled by MD3_XYZ_SCALE again and moved,
    // which left every md3 box 64 times too small - harmless until the blood's
    // mesh trace rejected on it (11-15: no blood on md3 pickups and barrels).
    dst_frame = model->frames;
    for (i = 0; i < header.num_frames; i++) {
        dst_frame->radius = RadiusFromBounds(dst_frame->bounds[0], dst_frame->bounds[1]);
        dst_frame++;
    }

	// no smooth_model_normals: the authored normals are better than any
	// rebuilt from 1/64-unit positions (see the note above it)

	// one tangent across the exporter's split vertices - see tangent_weld_roots
	compute_missing_model_tangents_ex(model, true);

	extract_model_lights(model);

	Hunk_End(&model->hunk);
	return Q_ERR_SUCCESS;

fail:
	Hunk_Free(&model->hunk);
	return ret;
}
#endif

int MOD_LoadIQM_RTX(model_t* model, const void* rawdata, size_t length, const char* mod_name)
{
	Hunk_Begin(&model->hunk, 0x4000000);
	model->type = MOD_ALIAS;

	int res = MOD_LoadIQM_Base(model, rawdata, length, mod_name), ret;

	if (res != Q_ERR_SUCCESS)
	{
		Hunk_Free(&model->hunk);
		return res;
	}

	char base_path[MAX_QPATH];
	COM_FilePath(mod_name, base_path, sizeof(base_path));

	CHECK(model->meshes = MOD_Malloc(sizeof(maliasmesh_t) * model->iqmData->num_meshes));
	model->nummeshes = (int)model->iqmData->num_meshes;
	model->numframes = 1; // these are baked frames, so that the VBO uploader will only make one copy of the vertices

	for (unsigned model_idx = 0; model_idx < model->iqmData->num_meshes; model_idx++)
	{
		iqm_mesh_t* iqm_mesh = &model->iqmData->meshes[model_idx];
		maliasmesh_t* mesh = &model->meshes[model_idx];

		mesh->indices = iqm_mesh->data->indices ? (int*)iqm_mesh->data->indices + iqm_mesh->first_triangle * 3 : NULL;
		mesh->positions = iqm_mesh->data->positions ? (vec3_t*)(iqm_mesh->data->positions + iqm_mesh->first_vertex * 3) : NULL;
		mesh->normals = iqm_mesh->data->normals ? (vec3_t*)(iqm_mesh->data->normals + iqm_mesh->first_vertex * 3) : NULL;
		mesh->tex_coords = iqm_mesh->data->texcoords ? (vec2_t*)(iqm_mesh->data->texcoords + iqm_mesh->first_vertex * 2) : NULL;
		mesh->tangents = iqm_mesh->data->tangents ? (vec3_t*)(iqm_mesh->data->tangents + iqm_mesh->first_vertex * 3) : NULL;
		mesh->blend_indices = iqm_mesh->data->blend_indices ? (uint32_t*)(iqm_mesh->data->blend_indices + iqm_mesh->first_vertex * 4) : NULL;
		mesh->blend_weights = iqm_mesh->data->blend_weights ? (uint32_t*)(iqm_mesh->data->blend_weights + iqm_mesh->first_vertex * 4) : NULL;

		mesh->numindices = (int)(iqm_mesh->num_triangles * 3);
		mesh->numverts = (int)iqm_mesh->num_vertexes;
		mesh->numtris = (int)iqm_mesh->num_triangles;

		// convert the indices from IQM global space to mesh-local space; fix winding order.
		for (unsigned triangle_idx = 0; triangle_idx < iqm_mesh->num_triangles; triangle_idx++)
		{
			int tri[3];
			tri[0] = mesh->indices[triangle_idx * 3 + 0];
			tri[1] = mesh->indices[triangle_idx * 3 + 1];
			tri[2] = mesh->indices[triangle_idx * 3 + 2];

			mesh->indices[triangle_idx * 3 + 0] = tri[2] - (int)iqm_mesh->first_vertex;
			mesh->indices[triangle_idx * 3 + 1] = tri[1] - (int)iqm_mesh->first_vertex;
			mesh->indices[triangle_idx * 3 + 2] = tri[0] - (int)iqm_mesh->first_vertex;
		}

	    char filename[MAX_QPATH];
		Q_snprintf(filename, sizeof(filename), "%s/%s.pcx", base_path, iqm_mesh->material);
		pbr_material_t* mat = MAT_Find(filename, IT_SKIN, IF_NONE);
		assert(mat); // it's either found or created
		
		mesh->materials[0] = mat;
		mesh->numskins = 1; // looks like IQM only supports one skin?
	}

	compute_missing_model_tangents(model);

	extract_model_lights(model);

	Hunk_End(&model->hunk);
	
	return Q_ERR_SUCCESS;

fail:
	return ret;
}

/*
A DOOM 3 EYE ("deform eyeBall", common/d3material.c d3material_t.eyeball).
The mesh is three pieces: the eyeball, and two lone triangles - the nearer
marks the point the eye turns about, the farther the point it looks at. The
iris image is laid on the eyeball square to that line and centred on it, an
image unit to a unit of length, then scaled about its centre by the stage's
centerScale; the turning point's triangle says which way is up. The two
markers are not drawn.

Doom 3 laid it on each frame from the posed mesh, and so does
instance_geometry.comp (d3_eye, pt_d3_eye_project) for a skinned model: the
markers stay in the mesh, flagged (TEXTURE_FLAG_D3_EYE), and are collapsed
there. An eyeball's corners follow the lids, so the iris laid on here, once,
in the bind pose, squashed with every blink (Matt, 2026-11-28: "The iris and
pupil stretch and squish as they eyes open and close") and looked straight
ahead; it is kept for pt_d3_eye_project 0, and for a model that is not
skinned, which loses its markers here.
*/
#define D3_EYE_ISLANDS  8

static int d3_eye_root(int *parent, int v)
{
	while (parent[v] != v)
	{
		parent[v] = parent[parent[v]];
		v = parent[v];
	}
	return v;
}

static void d3_eyeball_texcoords(maliasmesh_t *mesh, const float scale[2], bool skinned, const char *name)
{
	const int numverts = mesh->numverts, numtris = mesh->numtris;
	if (numverts <= 0 || numtris <= 0)
		return;

	// the pieces: triangles joined by a shared corner
	int *parent = Z_Malloc(sizeof(int) * numverts);
	for (int v = 0; v < numverts; v++)
		parent[v] = v;
	for (int t = 0; t < numtris; t++)
	{
		const int *tri = mesh->indices + t * 3;
		for (int k = 1; k < 3; k++)
		{
			int a = d3_eye_root(parent, tri[0]), b = d3_eye_root(parent, tri[k]);
			if (a != b)
				parent[b] = a;
		}
	}

	struct {
		int     root, tris, first_tri;
		vec3_t  mins, maxs, mid;
	} piece[D3_EYE_ISLANDS];
	int numpieces = 0;
	int *piece_of = Z_Malloc(sizeof(int) * numtris);
	for (int t = 0; t < numtris; t++)
	{
		const int *tri = mesh->indices + t * 3;
		const int root = d3_eye_root(parent, tri[0]);
		int p = 0;
		while (p < numpieces && piece[p].root != root)
			p++;
		if (p == numpieces)
		{
			if (numpieces == D3_EYE_ISLANDS)
			{
				numpieces++;
				break;
			}
			piece[p].root = root;
			piece[p].tris = 0;
			piece[p].first_tri = t;
			ClearBounds(piece[p].mins, piece[p].maxs);
			numpieces++;
		}
		piece_of[t] = p;
		piece[p].tris++;
		for (int k = 0; k < 3; k++)
			AddPointToBounds(mesh->positions[tri[k]], piece[p].mins, piece[p].maxs);
	}
	Z_Free(parent);

	bool ok = numpieces == 3;
	int eye_origin_tri = -1, eye_focus_tri = -1;
	for (int p = 0; ok && p < numpieces; p++)
	{
		VectorAdd(piece[p].mins, piece[p].maxs, piece[p].mid);
		VectorScale(piece[p].mid, 0.5f, piece[p].mid);
	}

	for (int p = 0; ok && p < numpieces; p++)
	{
		if (piece[p].tris < 2)
			continue;

		// the other two, nearer first
		int near_p = -1, far_p = -1;
		float near_d = 0, far_d = 0;
		for (int q = 0; q < numpieces; q++)
		{
			if (q == p)
				continue;
			float d = Distance(piece[q].mid, piece[p].mid);
			if (near_p < 0 || d < near_d)
			{
				far_p = near_p; far_d = near_d;
				near_p = q; near_d = d;
			}
			else if (far_p < 0 || d < far_d)
			{
				far_p = q; far_d = d;
			}
		}
		if (near_p < 0 || far_p < 0)
		{
			ok = false;
			break;
		}

		eye_origin_tri = piece[near_p].first_tri;
		eye_focus_tri = piece[far_p].first_tri;

		vec3_t dir, e1, e2, up, side;
		VectorSubtract(piece[far_p].mid, piece[near_p].mid, dir);
		VectorNormalize(dir);

		// the turning point's triangle, in the file's winding (this mesh's
		// corners are already reversed)
		const int *mark = mesh->indices + piece[near_p].first_tri * 3;
		VectorSubtract(mesh->positions[mark[1]], mesh->positions[mark[2]], e1);
		VectorSubtract(mesh->positions[mark[0]], mesh->positions[mark[2]], e2);
		VectorNormalize(e1);
		VectorNormalize(e2);
		CrossProduct(e1, e2, up);
		CrossProduct(up, dir, side);
		VectorMA(up, -DotProduct(up, dir), dir, up);
		VectorMA(side, -DotProduct(side, dir), dir, side);
		VectorNormalize(up);
		VectorNormalize(side);

		for (int t = 0; t < numtris; t++)
		{
			if (piece_of[t] != p)
				continue;
			for (int k = 0; k < 3; k++)
			{
				const int v = mesh->indices[t * 3 + k];
				vec3_t local;
				VectorSubtract(mesh->positions[v], piece[near_p].mid, local);
				mesh->tex_coords[v][0] = 0.5f + scale[0] * DotProduct(local, up);
				mesh->tex_coords[v][1] = 0.5f + scale[1] * DotProduct(local, side);
			}
		}
	}

	if (!ok)
	{
		// not an eye made as Doom 3 wants: its image's corner, which is cut away
		Com_DPrintf("%s: an eyeball of %d pieces, not drawn\n", name, numpieces);
		for (int v = 0; v < numverts; v++)
			mesh->tex_coords[v][0] = mesh->tex_coords[v][1] = 0.f;
	}
	else if (skinned && numtris <= 127 && eye_origin_tri >= 0 && eye_focus_tri >= 0)
	{
		// laid on per frame from the posed markers (instance_geometry.comp)
		mesh->d3_eye = true;
		mesh->d3_eye_origin_tri = eye_origin_tri;
		mesh->d3_eye_focus_tri = eye_focus_tri;
		mesh->d3_eye_scale[0] = scale[0];
		mesh->d3_eye_scale[1] = scale[1];
	}
	else
	{
		// the markers go: the eyeball's triangles to the front
		int kept = 0;
		for (int t = 0; t < numtris; t++)
		{
			if (piece[piece_of[t]].tris < 2)
				continue;
			if (kept != t)
				memmove(mesh->indices + kept * 3, mesh->indices + t * 3, sizeof(int) * 3);
			kept++;
		}
		mesh->numtris = kept;
		mesh->numindices = kept * 3;
	}
	Z_Free(piece_of);
}

/*
=================================================================

  md5_d3_unsmoothed_frames

  A Doom 3 material marked "unsmoothedTangents" (270 of them: nearly every
  character, monster and weapon) did not shade its model with smoothed
  normals. Each corner took the normal and tangents of ONE triangle, the
  biggest that uses it (R_BuildDominantTris, DeriveUnsmoothedTangents), and
  renderbump baked the normal map against exactly that frame
  (renderbump.cpp: "traceNormal will differ from normal if the surface uses
  unsmoothedTangents"). The map undoes the faceting the frame has.

  model_md5.c gives every md5 welded smooth normals, which suits the
  rerelease's models and Doom 3's smoothed-tangent heads, but on these the
  map then tilts an already smooth normal a second time. Worst where the
  low-poly mesh has a ridge - a mirrored face's centre line, where each half's
  map leans toward the middle (Matt, 2026-12-06, the fat zombie: "seams
  going down the center of their heads"). Measured offline, zfat in its bind
  pose with fatty_local.tga: across the mirror line the shaded normal jumped
  42 deg at the median (p90 72) with the smooth frames, 3.5 with these; over
  the whole body the two differ by 16 deg at the median.

  So such a mesh gets Doom 3's frames here, for the path tracer only: own
  copies in the hunk, so iqmData's smooth normals stay for GL, software, the
  wounds and the blood traces. The tangent is dP/ds of the triangle (the
  shader flips the bitangent per triangle by its UV winding, as Doom 3's
  normalizationScale sign does). The indices are already reversed (above),
  which makes cross(B - A, C - A) Doom 3's own cross(c - a, b - a) in the
  file's order: outward. Bind pose; the skinning turns them with the bones,
  where Doom 3 rederived them from each frame's positions.

  A CORNER WHOSE FRAME POINTS INTO ITS OWN FACES KEEPS THE SMOOTH ONE (Matt,
  2026-12-09, a dead cacodemon in commoutside: "something is messed up with
  the cacodemon skin/model" - dark folded-paper wedges). On a thin spike the
  biggest triangle at a corner can be another side of the spike, so its normal
  is more than 90 degrees from the faces on this side: the cacodemon's two long
  side spikes are nearly all such corners (197 of its 823). Renderbump could
  not bake that back - Doom 3's own shaded normal there is 55-83 deg off the
  face, hidden by the material's noselfshadow - and the path tracer shades
  from the flat face, so those faces shadowed themselves black. Measured
  offline (bind pose, 40 shadowed directions): the spike faces went black with
  these frames, lit with the smooth ones. Such a corner takes back the smooth
  normal and tangent it had before (mesh->normals; the summed tangents, as
  compute_missing_model_tangents makes them). The fat zombie's mirror line
  keeps its fix (36 of 896 corners fall back; mirror-line jump median 3.4 deg,
  p90 20.4, as without). d3_unsmoothed_tangents 2 = Doom 3's frames on every
  corner, the 12-06 build (vid_restart).

=================================================================
*/

/* The frames themselves: nv corners of these triangles (local, in the loader's
   reversed winding), `smooth` their welded smooth normals (the fallback), into
   normals and tangents (nv each). How many corners face in, had no texture
   area, or kept the smooth frame, into stats[3]. */
static void d3_unsmoothed_core(int nv, const vec3_t *positions, const vec2_t *tex_coords, const vec3_t *smooth,
							   const int *indices, int numtris, bool keep_inward, vec3_t *normals, vec3_t *tangents,
							   int stats[3])
{
	vec3_t *tsum = Z_Mallocz(sizeof(vec3_t) * nv);
	float *best = Z_Malloc(sizeof(float) * nv);
	int flipped = 0, no_uv = 0;

	for (int v = 0; v < nv; v++)
	{
		best[v] = -1.f;
		VectorCopy(smooth[v], normals[v]);
		VectorClear(tangents[v]);
	}

	for (int tri = 0; tri < numtris; tri++)
	{
		const int *ix = indices + tri * 3;
		const float *pA = positions[ix[0]], *pB = positions[ix[1]], *pC = positions[ix[2]];
		const float *tA = tex_coords[ix[0]], *tB = tex_coords[ix[1]], *tC = tex_coords[ix[2]];
		vec3_t dP0, dP1, n, t = { 0, 0, 0 };
		vec2_t dt0, dt1;

		VectorSubtract(pB, pA, dP0);
		VectorSubtract(pC, pA, dP1);
		Vector2Subtract(tB, tA, dt0);
		Vector2Subtract(tC, tA, dt1);
		CrossProduct(dP0, dP1, n);
		const float area = VectorNormalize(n);

		const float inv_r = dt0[0] * dt1[1] - dt1[0] * dt0[1];
		const bool has_t = inv_r != 0.f;
		if (has_t)
		{
			const float r = 1.f / inv_r;
			for (int k = 0; k < 3; k++)
				t[k] = (dt1[1] * dP0[k] - dt0[1] * dP1[k]) * r;
			VectorNormalize(t);
		}

		for (int k = 0; k < 3; k++)
		{
			const int v = ix[k];
			if (has_t)
				VectorAdd(tsum[v], t, tsum[v]);
			// as R_BuildDominantTris: the biggest triangle, a later one on a tie
			if (area < best[v] || area <= 0.f)
				continue;
			best[v] = area;
			VectorCopy(n, normals[v]);
			VectorCopy(t, tangents[v]);    // zero if this one has no texture area
		}
	}

	// a corner whose biggest triangle faces away from another face it is on
	// (more than 90 deg): the smooth frame, see the note above
	int smoothed = 0;
	if (!keep_inward)
	{
		for (int tri = 0; tri < numtris; tri++)
		{
			const int *ix = indices + tri * 3;
			vec3_t dP0, dP1, n;
			VectorSubtract(positions[ix[1]], positions[ix[0]], dP0);
			VectorSubtract(positions[ix[2]], positions[ix[0]], dP1);
			CrossProduct(dP0, dP1, n);
			if (VectorNormalize(n) <= 0.f)
				continue;
			for (int k = 0; k < 3; k++)
			{
				const int v = ix[k];
				if (best[v] > 0.f && DotProduct(normals[v], n) < 0.f)
					best[v] = 0.f;    // marked: no Doom 3 frame for this corner
			}
		}
		for (int v = 0; v < nv; v++)
		{
			if (best[v] != 0.f)
				continue;
			VectorCopy(smooth[v], normals[v]);
			VectorCopy(tsum[v], tangents[v]);    // none: made below, as for no texture area
			VectorNormalize(tangents[v]);
			smoothed++;
		}
	}

	for (int v = 0; v < nv; v++)
	{
		if (best[v] > 0.f && DotProduct(normals[v], smooth[v]) < 0.f)
			flipped++;
		if (VectorLength(tangents[v]) > 0.5f)
			continue;
		// its biggest triangle has no texture area: the others' tangents, as
		// compute_missing_model_tangents, or anything along the surface
		no_uv++;
		VectorCopy(tsum[v], tangents[v]);
		if (VectorNormalize(tangents[v]) == 0.f)
		{
			vec3_t up = { 0, 0, 1 };
			if (fabsf(normals[v][2]) > 0.9f)
				VectorSet(up, 1, 0, 0);
			CrossProduct(up, normals[v], tangents[v]);
			VectorNormalize(tangents[v]);
		}
	}

	stats[0] = flipped;
	stats[1] = no_uv;
	stats[2] = smoothed;
	Z_Free(tsum);
	Z_Free(best);
}

static void md5_d3_unsmoothed_frames(model_t *model, maliasmesh_t *mesh, const char *mod_name, bool keep_inward)
{
	const int nv = mesh->numverts;
	vec3_t *normals = MOD_Malloc(sizeof(vec3_t) * nv);
	vec3_t *tangents = MOD_Malloc(sizeof(vec3_t) * nv);
	int stats[3];

	if (!normals || !tangents)
		return;
	d3_unsmoothed_core(nv, mesh->positions, mesh->tex_coords, mesh->normals, mesh->indices, mesh->numtris,
					   keep_inward, normals, tangents, stats);

	Com_DPrintf("%s: unsmoothedTangents frames, %d corners (%d facing in, %d without texture area, %d smooth: facing away from a face)\n",
				mod_name, nv, stats[0], stats[1], stats[2]);

	mesh->normals = normals;
	mesh->tangents = tangents;
}

/*
=================================================================

  DOOM 3'S FRAMES ON A SMOOTHED FACE (d3_tess_frames, at model load)

  Matt, 2026-12-14, the goggled guard at mars_city1's checkpoint with
  d3_tess_heads 1: "This character still looks like has a butt crack in the
  middle of his face". A tessellated section was left the smooth frames
  (compute_missing_model_tangents over its small triangles): its corners were
  no longer Doom 3's, so md5_d3_unsmoothed_frames above was skipped - and the
  mirror line's seam, which those frames took off on 12-06 (the fat zombie:
  42 deg across it smooth, 3.5 with Doom 3's), came back on every smoothed
  face whose material says unsmoothedTangents (zsechead3: renderbump baked).
  Renderbump baked the map against Doom 3's frames on the OLD triangles, each
  point's the blend of its triangle's corners' (one triangle per corner, as
  above). So that is what each point gets here: the frames made on the
  section's old triangles (the tessellator kept them, and its old corners are
  its first points, unmoved), blended by the shares the point was made from
  (iqm_mesh_t.parents) - an edge's point from the edge's two ends, as Doom 3
  interpolated along it. The smoothed shape stays; the face is shaded as Doom
  3 baked it. 0: the smooth frames on a smoothed face, as before.

  BUT ONLY ON THE MIRROR LINE (d3_tess_frames 2, the default; Matt, the same
  evening, with 1: "now the heads you can see polygon edges again where they
  were more smooth before", "It doesn't look tessalated anymore. I just
  wanted to see if I could smooth out the low polygon look without warping
  the look of the characters"). Doom 3's frames are the flat model's shading
  - the faceting tessellation was there to take off. The smooth frames went
  wrong only where each half's map leans toward the middle: the mirror line.
  So 2 keeps the smooth frames everywhere and gives the line Doom 3's,
  fading out across the old triangles beside it. 1: Doom 3's everywhere.

=================================================================
*/

// a corner key for mirror_corners: its place and its texture coordinates
typedef struct {
	float	k[5];
	int		v;
} d3_corner_key_t;

static int d3_corner_key_cmp(const void *a, const void *b)
{
	const d3_corner_key_t *x = a, *y = b;
	for (int i = 0; i < 5; i++)
		if (x->k[i] != y->k[i])
			return x->k[i] < y->k[i] ? -1 : 1;
	return 0;
}

// the old corners on a mirror line: two of them in one place with the same
// texture coordinates (MD5_SplitMirroredVerts' copies) - 1 there, else 0
static void mirror_corners(int nv, const vec3_t *positions, const vec2_t *tex_coords, float *w)
{
	d3_corner_key_t *keys = Z_Malloc(sizeof(*keys) * max(nv, 1));
	for (int v = 0; v < nv; v++)
	{
		VectorCopy(positions[v], keys[v].k);
		keys[v].k[3] = tex_coords[v][0];
		keys[v].k[4] = tex_coords[v][1];
		keys[v].v = v;
		w[v] = 0.f;
	}
	qsort(keys, nv, sizeof(*keys), d3_corner_key_cmp);
	for (int i = 1; i < nv; i++)
	{
		if (d3_corner_key_cmp(&keys[i - 1], &keys[i]))
			continue;
		w[keys[i - 1].v] = 1.f;
		w[keys[i].v] = 1.f;
	}
	Z_Free(keys);
}

static void md5_d3_unsmoothed_frames_tess(model_t *model, maliasmesh_t *mesh, const iqm_mesh_t *iqm_mesh,
										  const char *mod_name, bool keep_inward, int mode)
{
	const int nv = mesh->numverts;
	const int old_nv = (int)iqm_mesh->old_vertexes, old_nt = (int)iqm_mesh->old_triangles;
	if (old_nv <= 0 || old_nt <= 0 || old_nv > nv || !iqm_mesh->old_indices || !iqm_mesh->parents ||
		!iqm_mesh->parent_weights)
		return;

	vec3_t *normals = MOD_Malloc(sizeof(vec3_t) * nv);
	vec3_t *tangents = MOD_Malloc(sizeof(vec3_t) * nv);
	int *old_indices = Z_Malloc(sizeof(int) * 3 * old_nt);
	vec3_t *old_normals = Z_Malloc(sizeof(vec3_t) * old_nv);
	vec3_t *old_tangents = Z_Malloc(sizeof(vec3_t) * old_nv);
	if (!normals || !tangents)
	{
		Z_Free(old_indices);
		Z_Free(old_normals);
		Z_Free(old_tangents);
		return;
	}

	// the old triangles, reversed as the loader reverses the new ones
	for (int t = 0; t < old_nt; t++)
	{
		old_indices[t * 3 + 0] = (int)iqm_mesh->old_indices[t * 3 + 2];
		old_indices[t * 3 + 1] = (int)iqm_mesh->old_indices[t * 3 + 1];
		old_indices[t * 3 + 2] = (int)iqm_mesh->old_indices[t * 3 + 0];
	}
	int stats[3];
	d3_unsmoothed_core(old_nv, mesh->positions, mesh->tex_coords, mesh->normals, old_indices, old_nt,
					   keep_inward, old_normals, old_tangents, stats);

	/* mode 2, ONLY ON THE MIRROR LINE: the smooth frames everywhere - the
	   normals the tessellator gave (its patch's), the tangents summed over
	   the small triangles, exactly as compute_missing_model_tangents makes
	   them - but Doom 3's on the line, fading out over the old triangles next
	   to it (each point by its old corners' shares: 1 on the line, 0 off it). */
	float *line_w = NULL;
	vec3_t *smooth_t = NULL;
	int on_line = 0;
	if (mode == 2)
	{
		line_w = Z_Malloc(sizeof(float) * old_nv);
		mirror_corners(old_nv, mesh->positions, mesh->tex_coords, line_w);
		for (int c = 0; c < old_nv; c++)
			on_line += line_w[c] > 0.f;
		smooth_t = Z_Mallocz(sizeof(vec3_t) * nv);
		for (int tri = 0; tri < mesh->numtris; tri++)
		{
			const int *ix = mesh->indices + tri * 3;
			vec3_t dP0, dP1;
			vec2_t dt0, dt1;
			VectorSubtract(mesh->positions[ix[1]], mesh->positions[ix[0]], dP0);
			VectorSubtract(mesh->positions[ix[2]], mesh->positions[ix[0]], dP1);
			Vector2Subtract(mesh->tex_coords[ix[1]], mesh->tex_coords[ix[0]], dt0);
			Vector2Subtract(mesh->tex_coords[ix[2]], mesh->tex_coords[ix[0]], dt1);
			const float inv_r = dt0[0] * dt1[1] - dt1[0] * dt0[1];
			if (inv_r == 0.f)
				continue;
			const float r = 1.f / inv_r;
			vec3_t t;
			for (int k = 0; k < 3; k++)
				t[k] = (dt1[1] * dP0[k] - dt0[1] * dP1[k]) * r;
			VectorNormalize(t);
			for (int k = 0; k < 3; k++)
				VectorAdd(smooth_t[ix[k]], t, smooth_t[ix[k]]);
		}
	}

	int bad = 0, blended = 0;
	for (int v = 0; v < nv; v++)
	{
		const uint32_t *p = iqm_mesh->parents + v * 3;
		const float *w = iqm_mesh->parent_weights + v * 3;
		vec3_t n = { 0, 0, 0 }, t = { 0, 0, 0 };
		float lw = 0.f;
		for (int k = 0; k < 3; k++)
		{
			if (p[k] >= (uint32_t)old_nv || w[k] == 0.f)
				continue;
			VectorMA(n, w[k], old_normals[p[k]], n);
			VectorMA(t, w[k], old_tangents[p[k]], t);
			if (line_w)
				lw += w[k] * line_w[p[k]];
		}
		if (VectorNormalize(n) == 0.f)
		{
			VectorCopy(mesh->normals[v], n);
			bad++;
		}
		if (mode == 2)
		{
			// off the line: the smooth frame as it was; near it, toward Doom 3's
			vec3_t sn, st;
			VectorCopy(mesh->normals[v], sn);
			VectorCopy(smooth_t[v], st);
			VectorNormalize(st);
			lw = min(max(lw, 0.f), 1.f);
			if (lw <= 0.f)
			{
				VectorCopy(sn, normals[v]);
				VectorCopy(st, tangents[v]);
				continue;
			}
			blended++;
			for (int k = 0; k < 3; k++)
			{
				n[k] = sn[k] + (n[k] - sn[k]) * lw;
				t[k] = st[k] + (t[k] - st[k]) * lw;
			}
			if (VectorNormalize(n) == 0.f)
				VectorCopy(sn, n);
		}
		// the tangent along the surface
		VectorMA(t, -DotProduct(t, n), n, t);
		if (VectorNormalize(t) == 0.f)
		{
			vec3_t up = { 0, 0, 1 };
			if (fabsf(n[2]) > 0.9f)
				VectorSet(up, 1, 0, 0);
			CrossProduct(up, n, t);
			VectorNormalize(t);
		}
		VectorCopy(n, normals[v]);
		VectorCopy(t, tangents[v]);
	}
	Z_Free(line_w);
	Z_Free(smooth_t);

	Com_DPrintf("%s: unsmoothedTangents frames on a smoothed section (mode %d): %d old corners (%d facing in, %d without texture area, "
				"%d smooth, %d on a mirror line), onto %d points (%d with none, %d near the line)\n",
				mod_name, mode, old_nv, stats[0], stats[1], stats[2], on_line, nv, bad, blended);

	mesh->normals = normals;
	mesh->tangents = tangents;
	Z_Free(old_indices);
	Z_Free(old_normals);
	Z_Free(old_tangents);
}

int MOD_LoadMD5_RTX(model_t *model, const void *rawdata, size_t length, const char *mod_name)
{
	int ret;

	Hunk_Begin(&model->hunk, 0x4000000);
	model->type = MOD_ALIAS;

	int res = MOD_LoadMD5_Base(model, rawdata, length, mod_name);

	if (res != Q_ERR_SUCCESS)
	{
		Hunk_Free(&model->hunk);
		return res;
	}

	CHECK(model->meshes = MOD_Malloc(sizeof(maliasmesh_t) * model->iqmData->num_meshes));
	model->nummeshes = (int)model->iqmData->num_meshes;
	model->numframes = 1; // baked frames, so the VBO uploader makes one copy of the vertices

	/* A DOOM 3 .md5mesh ("doom3/models/md5/..." or "d3xp/...", drawn for Doom
	   3's own game, client/doom3.c) names a Doom 3 material per mesh - its
	   "shader" - not a Quake II skin list: each mesh wears its own, found as
	   the world's are (common/d3material.c through MAT_Find). */
	char d3_game[8] = { 0 };
	if (!Q_strncasecmp(mod_name, "doom3/", 6))
		Q_strlcpy(d3_game, "doom3", sizeof(d3_game));
	else if (!Q_strncasecmp(mod_name, "d3xp/", 5))
		Q_strlcpy(d3_game, "d3xp", sizeof(d3_game));

	// every mesh of a model shares the one skin list, exactly as the md2's did;
	// which image each skin is comes from model_md5.c, shared with GL and software
	md5_skin_t skins[MAX_ALIAS_SKINS];
	pbr_material_t *shared_materials[MAX_ALIAS_SKINS] = { 0 };
	int numskins = d3_game[0] ? 0 : MD5_ResolveSkins(mod_name, skins);

	for (int i = 0; i < numskins; i++)
	{
		shared_materials[i] = MAT_Find(skins[i].path, IT_SKIN, IF_NONE);
		assert(shared_materials[i]);

		// the classic material's tuning - see MD5_LoadSkinsFromMD2
		if (skins[i].inherit[0])
			MAT_InheritScalars(shared_materials[i], skins[i].inherit);
	}

	for (unsigned model_idx = 0; model_idx < model->iqmData->num_meshes; model_idx++)
	{
		iqm_mesh_t *iqm_mesh = &model->iqmData->meshes[model_idx];
		maliasmesh_t *mesh = &model->meshes[model_idx];

		mesh->indices = (int *)model->iqmData->indices + iqm_mesh->first_triangle * 3;
		mesh->positions = (vec3_t *)(model->iqmData->positions + iqm_mesh->first_vertex * 3);
		mesh->normals = (vec3_t *)(model->iqmData->normals + iqm_mesh->first_vertex * 3);
		mesh->tex_coords = (vec2_t *)(model->iqmData->texcoords + iqm_mesh->first_vertex * 2);
		mesh->tangents = NULL;
		mesh->blend_indices = (uint32_t *)(model->iqmData->blend_indices + iqm_mesh->first_vertex * 4);
		mesh->blend_weights = (uint32_t *)(model->iqmData->blend_weights + iqm_mesh->first_vertex * 4);

		mesh->numindices = (int)(iqm_mesh->num_triangles * 3);
		mesh->numverts = (int)iqm_mesh->num_vertexes;
		mesh->numtris = (int)iqm_mesh->num_triangles;

		// the loader emits global indices in the file's winding; make them
		// mesh local and reverse them, as the IQM and MD2 paths both do
		for (unsigned triangle_idx = 0; triangle_idx < iqm_mesh->num_triangles; triangle_idx++)
		{
			int tri[3];
			tri[0] = mesh->indices[triangle_idx * 3 + 0];
			tri[1] = mesh->indices[triangle_idx * 3 + 1];
			tri[2] = mesh->indices[triangle_idx * 3 + 2];

			mesh->indices[triangle_idx * 3 + 0] = tri[2] - (int)iqm_mesh->first_vertex;
			mesh->indices[triangle_idx * 3 + 1] = tri[1] - (int)iqm_mesh->first_vertex;
			mesh->indices[triangle_idx * 3 + 2] = tri[0] - (int)iqm_mesh->first_vertex;
		}

		if (d3_game[0])
		{
			char name[MAX_QPATH * 2];
			Q_concat(name, sizeof(name), d3_game, "/", iqm_mesh->material);
			memset(mesh->materials, 0, sizeof(mesh->materials));
			mesh->materials[0] = MAT_Find(name, IT_SKIN, IF_NONE);
			mesh->numskins = 1;

			const d3material_t *d3 = D3Material_Find(name);
			if (d3 && d3->eyeball)
				d3_eyeball_texcoords(mesh, d3->eye_scale, model->iqmData->blend_indices != NULL, mod_name);
			// Doom 3 takes the flag from the mesh's own material, whatever skin it wears
			// 0: the smooth frames, as before 12-06; 2: Doom 3's on every corner, as 12-06 (vid_restart)
			else if (d3 && d3->unsmoothed_tangents && !iqm_mesh->tessellated &&
					 Cvar_Get("d3_unsmoothed_tangents", "1", 0)->integer)
				md5_d3_unsmoothed_frames(model, mesh, mod_name, Cvar_Get("d3_unsmoothed_tangents", "1", 0)->integer == 2);
			// ... and on a smoothed one, from its old triangles (DOOM 3'S FRAMES ON A SMOOTHED FACE)
			else if (d3 && d3->unsmoothed_tangents && iqm_mesh->tessellated &&
					 Cvar_Get("d3_unsmoothed_tangents", "1", 0)->integer && Cvar_Get("d3_tess_frames", "2", 0)->integer)
				md5_d3_unsmoothed_frames_tess(model, mesh, iqm_mesh, mod_name,
											  Cvar_Get("d3_unsmoothed_tangents", "1", 0)->integer == 2,
											  Cvar_ClampInteger(Cvar_Get("d3_tess_frames", "2", 0), 1, 2));
		}
		else if (!Q_strncasecmp(iqm_mesh->material, "doom3/", 6) || !Q_strncasecmp(iqm_mesh->material, "d3xp/", 5))
		{
			/* ONE OF OURS FOR DOOM 3: a .md5mesh of the host's own, under the
			   game's models/, whose mesh names a Doom 3 material by its full
			   name - client/doom3.c GLASS SHARDS' models/d3/shards.md5mesh,
			   "doom3/textures/glass/glass1" - wears that, not the skin list
			   (no .md2 is beside it: MD5_ResolveSkins' last guess, skin.png,
			   is nothing). No Quake II mesh names one. The entity swaps its
			   pane's glass onto it as it draws (MAT_Remapped). */
			memset(mesh->materials, 0, sizeof(mesh->materials));
			mesh->materials[0] = MAT_Find(iqm_mesh->material, IT_SKIN, IF_NONE);
			mesh->numskins = 1;
		}
		else
		{
			memcpy(mesh->materials, shared_materials, sizeof(mesh->materials));
			mesh->numskins = numskins;
		}
	}

	// no smooth_model_normals: model_md5.c already welded these smooth, and
	// the crease test only cut seams back into them (see the note above it)

	compute_missing_model_tangents(model);

	extract_model_lights(model);

	Hunk_End(&model->hunk);

	return Q_ERR_SUCCESS;

fail:
	Hunk_Free(&model->hunk);
	return ret;
}

/*
DOOM 3'S STATIC MODELS - .lwo and .ase - as one-frame alias models, for the
entities Doom 3's own game moves (client/doom3.c: moveables, items, doors
made of model files...). common/d3model.c reads them into triangles with a
Doom 3 material each, as the map loader does for the ones it bakes into the
world; here they become one mesh per material. Both renderers take their
models from this file.

The triangles come wound as the .proc's; the alias path wants them the other
way round, exactly as the md5 path above reverses its own.

SPLIT FACES (Matt, 2026-12-01: "the bottom face of the lamp shares the same
material coordinates as the top of the lamp. So I can't make the bottom of
the lamp emissive without the top part being emissive"). A .mat entry's
split_faces names triangles of one model file - by their number in the file,
which every load of it gives them alike - and its material, an instance of
the one they wear, is drawn on them instead: they go in a mesh of their own
(MAT_FaceSplits). Each mesh keeps its triangles' numbers (d3_file_tris) for
'mat split_face_emissive' to name the face under the crosshair by.
*/
#define D3_MAX_SPLITS 16

// what the splits said when each model slot's Doom 3 model was made
// (MAT_FaceSplitSignature): another now, and vkpt_d3_models_resplit makes it again
static uint32_t d3_split_sig[MAX_RMODELS];

static int d3_int_cmp(const void *a, const void *b)
{
	const int x = *(const int *)a, y = *(const int *)b;
	return (x > y) - (x < y);
}

static const char *d3_mesh_game(const char *mod_name)
{
	if (!Q_strncasecmp(mod_name, "doom3/", 6))
		return "doom3";
	if (!Q_strncasecmp(mod_name, "d3xp/", 5))
		return "d3xp";
	return NULL;
}

int MOD_LoadD3Mesh_RTX(model_t *model, const void *rawdata, size_t length, const char *mod_name)
{
	const char *game = d3_mesh_game(mod_name);
	d3mesh_t src;
	int ret;

	if (!game || !D3Model_Load(mod_name, &src))
		return Q_ERR_INVALID_FORMAT;
	if (src.numtris <= 0 || src.nummaterials <= 0)
	{
		D3Model_Free(&src);
		return Q_ERR_INVALID_FORMAT;
	}

	/* A BUCKET A MESH: each material's own (0 .. nm - 1), then each split of
	   one (nm + s), its faces taken out of the material's */
	const int nm = src.nummaterials;
	int *count = Z_Mallocz(sizeof(int) * nm);
	for (int t = 0; t < src.numtris; t++)
	{
		int m = src.tris[t].material;
		if (m >= 0 && m < nm)
			count[m]++;
	}

	pbr_material_t **base = Z_Mallocz(sizeof(pbr_material_t *) * nm);
	mat_face_split_t splits[D3_MAX_SPLITS];
	int split_material[D3_MAX_SPLITS];
	int numsplits = 0;
	for (int m = 0; m < nm; m++)
	{
		if (!count[m])
			continue;
		char name[MAX_QPATH * 2];
		Q_concat(name, sizeof(name), game, "/", src.materials[m]);
		base[m] = MAT_Find(name, IT_SKIN, IF_NONE);
		const int n = MAT_FaceSplits(model->name, base[m], splits + numsplits, D3_MAX_SPLITS - numsplits);
		for (int s = 0; s < n; s++)
			split_material[numsplits + s] = m;
		numsplits += n;
	}

	const int numbuckets = nm + numsplits;
	int *bucket_count = Z_Mallocz(sizeof(int) * numbuckets);
	int *slot = Z_Malloc(sizeof(int) * numbuckets);
	int *tri_bucket = Z_Malloc(sizeof(int) * src.numtris);
	for (int t = 0; t < src.numtris; t++)
	{
		const int m = src.tris[t].material;
		int b = -1;
		if (m >= 0 && m < nm)
		{
			b = m;
			for (int s = 0; s < numsplits; s++)
			{
				if (split_material[s] == m
					&& bsearch(&t, splits[s].tris, splits[s].numtris, sizeof(int), d3_int_cmp))
				{
					b = nm + s;
					break;
				}
			}
			bucket_count[b]++;
		}
		tri_bucket[t] = b;
	}
	int nummeshes = 0;
	for (int b = 0; b < numbuckets; b++)
		slot[b] = bucket_count[b] ? nummeshes++ : -1;

	Hunk_Begin(&model->hunk, 0x4000000);
	model->type = MOD_ALIAS;
	model->numframes = 1;
	model->nummeshes = nummeshes;
	CHECK(model->meshes = MOD_Malloc(sizeof(maliasmesh_t) * nummeshes));
	CHECK(model->frames = MOD_Malloc(sizeof(maliasframe_t)));
	memset(model->meshes, 0, sizeof(maliasmesh_t) * nummeshes);

	maliasframe_t *frame = model->frames;
	VectorSet(frame->scale, 1, 1, 1);
	VectorClear(frame->translate);
	VectorCopy(src.mins, frame->bounds[0]);
	VectorCopy(src.maxs, frame->bounds[1]);
	frame->radius = RadiusFromBounds(frame->bounds[0], frame->bounds[1]);

	for (int b = 0; b < numbuckets; b++)
	{
		if (slot[b] < 0)
			continue;
		maliasmesh_t *mesh = &model->meshes[slot[b]];
		const int n = bucket_count[b];

		mesh->numtris = n;
		mesh->numverts = n * 3;
		mesh->numindices = n * 3;
		CHECK(mesh->indices = MOD_Malloc(sizeof(int) * mesh->numindices));
		CHECK(mesh->positions = MOD_Malloc(sizeof(vec3_t) * mesh->numverts));
		CHECK(mesh->normals = MOD_Malloc(sizeof(vec3_t) * mesh->numverts));
		CHECK(mesh->tex_coords = MOD_Malloc(sizeof(vec2_t) * mesh->numverts));
		CHECK(mesh->d3_file_tris = MOD_Malloc(sizeof(int) * n));
		mesh->tangents = NULL;
		mesh->blend_indices = NULL;
		mesh->blend_weights = NULL;

		mesh->materials[0] = b < nm ? base[b] : splits[b - nm].mat;
		mesh->numskins = 1;
		mesh->numtris = 0;      // the fill count, back to n below
	}

	for (int t = 0; t < src.numtris; t++)
	{
		const d3mtri_t *tri = &src.tris[t];
		if (tri_bucket[t] < 0)
			continue;
		maliasmesh_t *mesh = &model->meshes[slot[tri_bucket[t]]];
		int first = mesh->numtris * 3;
		for (int k = 0; k < 3; k++)
		{
			VectorCopy(tri->v[k].xyz, mesh->positions[first + k]);
			VectorCopy(tri->v[k].normal, mesh->normals[first + k]);
			mesh->tex_coords[first + k][0] = tri->v[k].st[0];
			mesh->tex_coords[first + k][1] = tri->v[k].st[1];
		}
		mesh->indices[first + 0] = first + 2;
		mesh->indices[first + 1] = first + 1;
		mesh->indices[first + 2] = first + 0;
		mesh->d3_file_tris[mesh->numtris] = t;
		mesh->numtris++;
	}

	if (numsplits)
		Com_DPrintf("%s: %d face split%s drawn with a material of its own\n", model->name,
			numsplits, numsplits == 1 ? "" : "s");

	Z_Free(count);
	Z_Free(base);
	Z_Free(bucket_count);
	Z_Free(slot);
	Z_Free(tri_bucket);
	MAT_FreeFaceSplits(splits, numsplits);
	D3Model_Free(&src);

	compute_missing_model_tangents(model);
	extract_model_lights(model);

	if (model >= r_models && model < r_models + MAX_RMODELS)
		d3_split_sig[model - r_models] = MAT_FaceSplitSignature(model->name);

	Hunk_End(&model->hunk);
	return Q_ERR_SUCCESS;

fail:
	Z_Free(count);
	Z_Free(base);
	Z_Free(bucket_count);
	Z_Free(slot);
	Z_Free(tri_bucket);
	MAT_FreeFaceSplits(splits, numsplits);
	D3Model_Free(&src);
	Hunk_Free(&model->hunk);
	return ret;
}

extern model_vbo_t model_vertex_data[];

void MOD_Reference_RTX(model_t *model)
{
	int mesh_idx, skin_idx, frame_idx;

	// register any images used by the models
	switch (model->type) {
	case MOD_ALIAS:
		for (mesh_idx = 0; mesh_idx < model->nummeshes; mesh_idx++) {
			maliasmesh_t *mesh = &model->meshes[mesh_idx];
			for (skin_idx = 0; skin_idx < mesh->numskins; skin_idx++) {
				MAT_UpdateRegistration(mesh->materials[skin_idx]);
			}
		}
		break;
	case MOD_SPRITE:
		for (frame_idx = 0; frame_idx < model->numframes; frame_idx++) {
			model->spriteframes[frame_idx].image->registration_sequence = registration_sequence;
		}
		break;
	case MOD_EMPTY:
		break;
	default:
		Q_assert(!"bad model type");
	}

	model->registration_sequence = registration_sequence;
	model_vertex_data[model - r_models].registration_sequence = registration_sequence;
}

/*
===============================================================================

MOD_TraceMesh - a ray against an alias model's real triangles

Why this exists at all is in inc/refresh/models.h: the collision world only has
one axis-aligned box per entity, and a box is fine for stopping something and
useless for placing something.  Blood droplets are the caller.

Three things make it affordable:

  THE POSE CACHE.  Posing a model is per-vertex work and a burst of blood is
  sixty rays against the same body in the same frame.  So a pose is built once -
  every vertex position and normal in model space, plus one AABB per triangle -
  and keyed on (model, frame).  Snapping to the discrete frame rather than the
  renderer's interpolated one is what makes that key stand still: a corpse holds
  one frame forever and never rebuilds, and a walking monster rebuilds at the
  animation rate rather than the frame rate.

  THE PER-TRIANGLE AABB.  A droplet moves a few units per frame, so its segment's
  own bounding box is tiny and misses ~99% of the triangles outright.  Six
  compares to reject beats forty flops of Moller-Trumbore by enough to turn a
  1200-triangle monster from ~20us per ray into ~3us.

  FRONT FACES ONLY.  A droplet that starts inside a body - a wound spawns them on
  the skin and the spray cone points every way - leaves through the far side
  instead of sticking to the inside of the mesh where nobody would ever see it.

===============================================================================
*/

// Big enough for everything in the game: the largest monster here is the tank at
// 2160 triangles / 1821 vertices. A model over the limit simply gets no mesh
// trace, which degrades to the old behaviour for that model rather than failing.
#define MOD_TRACE_MAX_VERTS     8192
#define MOD_TRACE_MAX_TRIS      8192

// Three were enough for a couple of bodies being shot at once. Six since blood
// tests corpses and items too (cl_blood_skin, 11-15): their frames are frozen, so
// each holds a slot as long as blood flies near it.
#define MOD_TRACE_CACHE_SLOTS   6

typedef struct {
    const model_t *model;
    int         registration;   // model->registration_sequence, so a level
                                // change cannot match a recycled r_models slot
    int         frame;
    int         serial;         // LRU stamp
    bool        valid;

    int         numverts;
    int         numtris;
    vec3_t      positions[MOD_TRACE_MAX_VERTS];
    vec3_t      normals[MOD_TRACE_MAX_VERTS];
    vec2_t      st[MOD_TRACE_MAX_VERTS];        // the meshes' texture coordinates
    // Per triangle: its three vertex indices into the arrays above, and the
    // bounding box that rejects it.
    int         tris[MOD_TRACE_MAX_TRIS][3];
    vec3_t      tri_mins[MOD_TRACE_MAX_TRIS];
    vec3_t      tri_maxs[MOD_TRACE_MAX_TRIS];
    uint8_t     tri_mesh[MOD_TRACE_MAX_TRIS];   // which mesh it came from
    vec3_t      mins, maxs;                     // the whole pose
} mod_trace_pose_cache_t;

static mod_trace_pose_cache_t *mod_trace_cache;
static int mod_trace_serial;

// Skin one vertex or normal by the IQM blend matrices, matching get_triangle()
// in instance_geometry.comp: a mat3x4 applied as a row vector, weights summed
// and divided rather than assumed to be normalised.  w is 1 for a position and
// 0 for a direction.
static void mod_trace_skin(const float *pose_matrices, uint32_t indices, uint32_t weights,
                           const vec3_t in, float w, vec3_t out)
{
    float acc[12] = { 0 };
    float weight_sum = 0.f;

    for (int i = 0; i < 4; i++) {
        const uint32_t bone = (indices >> (i * 8)) & 0xff;
        const float weight = (float)((weights >> (i * 8)) & 0xff);

        if (weight <= 0.f)
            continue;

        const float *m = pose_matrices + bone * 12;
        for (int j = 0; j < 12; j++)
            acc[j] += m[j] * weight;

        weight_sum += weight;
    }

    if (weight_sum <= 0.f) {
        VectorCopy(in, out);
        return;
    }

    const float rcp = 1.f / weight_sum;
    const vec3_t p = { in[0] * rcp, in[1] * rcp, in[2] * rcp };
    const float pw = w * rcp;

    for (int j = 0; j < 3; j++)
        out[j] = acc[j * 4 + 0] * p[0] + acc[j * 4 + 1] * p[1]
               + acc[j * 4 + 2] * p[2] + acc[j * 4 + 3] * pw;
}

static bool mod_trace_build_pose(mod_trace_pose_cache_t *slot, const model_t *model, int frame)
{
    float pose_matrices[IQM_MAX_JOINTS * 12];
    const bool skinned = model->iqmData && model->iqmData->num_poses;

    slot->valid = false;
    slot->model = model;
    slot->registration = model->registration_sequence;
    slot->frame = frame;
    slot->numverts = 0;
    slot->numtris = 0;
    ClearBounds(slot->mins, slot->maxs);

    if (model->nummeshes > 256)
        return false;   // tri_mesh is a byte

    if (skinned) {
        entity_t e;

        if (model->iqmData->num_poses > IQM_MAX_JOINTS)
            return false;

        // R_ComputeIQMTransforms reads exactly these three fields.
        memset(&e, 0, sizeof(e));
        e.frame = frame;
        e.oldframe = frame;
        e.backlerp = 0.f;

        if (!R_ComputeIQMTransforms(model->iqmData, &e, pose_matrices))
            return false;
    }

    for (int mesh_idx = 0; mesh_idx < model->nummeshes; mesh_idx++) {
        const maliasmesh_t *mesh = &model->meshes[mesh_idx];
        const int base = slot->numverts;

        if (!mesh->positions || !mesh->normals || !mesh->indices || !mesh->tex_coords)
            return false;

        if (base + mesh->numverts > MOD_TRACE_MAX_VERTS)
            return false;

        if (slot->numtris + mesh->numtris > MOD_TRACE_MAX_TRIS)
            return false;

        if (skinned) {
            if (!mesh->blend_indices || !mesh->blend_weights)
                return false;

            for (int i = 0; i < mesh->numverts; i++) {
                mod_trace_skin(pose_matrices, mesh->blend_indices[i], mesh->blend_weights[i],
                               mesh->positions[i], 1.f, slot->positions[base + i]);
                mod_trace_skin(pose_matrices, mesh->blend_indices[i], mesh->blend_weights[i],
                               mesh->normals[i], 0.f, slot->normals[base + i]);
                VectorNormalize(slot->normals[base + i]);
            }
        } else {
            // MD2 and MD3 store every frame's vertices back to back.
            const int off = frame * mesh->numverts;

            for (int i = 0; i < mesh->numverts; i++) {
                VectorCopy(mesh->positions[off + i], slot->positions[base + i]);
                VectorCopy(mesh->normals[off + i], slot->normals[base + i]);
            }
        }

        for (int i = 0; i < mesh->numverts; i++) {
            // one set for every frame (md2/md3 and skinned alike)
            slot->st[base + i][0] = mesh->tex_coords[i][0];
            slot->st[base + i][1] = mesh->tex_coords[i][1];
            AddPointToBounds(slot->positions[base + i], slot->mins, slot->maxs);
        }

        slot->numverts += mesh->numverts;

        for (int i = 0; i < mesh->numtris; i++) {
            const int t = slot->numtris + i;
            int j;

            slot->tri_mesh[t] = (uint8_t)mesh_idx;

            for (j = 0; j < 3; j++) {
                const int idx = mesh->indices[i * 3 + j];

                if (idx < 0 || idx >= mesh->numverts)
                    return false;

                slot->tris[t][j] = base + idx;
            }

            ClearBounds(slot->tri_mins[t], slot->tri_maxs[t]);
            for (j = 0; j < 3; j++)
                AddPointToBounds(slot->positions[slot->tris[t][j]],
                                 slot->tri_mins[t], slot->tri_maxs[t]);
        }

        slot->numtris += mesh->numtris;
    }

    slot->valid = true;
    return true;
}

static mod_trace_pose_cache_t *mod_trace_get_pose(const model_t *model, int frame)
{
    mod_trace_pose_cache_t *slot = NULL;
    int oldest = INT_MAX;

    if (!mod_trace_cache) {
        mod_trace_cache = Z_Mallocz(sizeof(mod_trace_pose_cache_t) * MOD_TRACE_CACHE_SLOTS);
        if (!mod_trace_cache)
            return NULL;
    }

    for (int i = 0; i < MOD_TRACE_CACHE_SLOTS; i++) {
        mod_trace_pose_cache_t *c = &mod_trace_cache[i];

        if (c->model == model && c->frame == frame
            && c->registration == model->registration_sequence) {
            c->serial = ++mod_trace_serial;
            return c->valid ? c : NULL;
        }

        if (c->serial < oldest) {
            oldest = c->serial;
            slot = c;
        }
    }

    slot->serial = ++mod_trace_serial;

    if (!mod_trace_build_pose(slot, model, frame))
        return NULL;    // stays in the slot, so the failure is not re-derived

    return slot;
}

// Called on renderer shutdown. Every renderer init starts registration_sequence
// at 1 again and refills r_models from the front, so a slot kept across the
// restart could match a different model on the same r_models entry.
void MOD_TraceMeshShutdown_RTX(void)
{
    Z_Free(mod_trace_cache);
    mod_trace_cache = NULL;
}

// (model) made again in its slot: a pose kept for it names its old meshes
static void mod_trace_forget(const model_t *model)
{
    if (!mod_trace_cache)
        return;
    for (int i = 0; i < MOD_TRACE_CACHE_SLOTS; i++)
        if (mod_trace_cache[i].model == model)
            mod_trace_cache[i].model = NULL;
}

/*
SPLIT FACES CHANGED ('mat split_face_emissive', or an entry edited and 'mat
reload'): a Doom 3 model file loaded with other splits is made again from its
file in its OWN slot - its handle, which the client's entities hold, stays -
and the slot's buffers let go, so the next frame uploads it as new (both
renderers: vkpt_vertex_buffer_invalidate_model_vbo). Between frames: a console
command.
*/
int vkpt_d3_models_resplit(void)
{
	int made = 0;

	for (int i = 0; i < r_numModels; i++)
	{
		model_t *model = &r_models[i];
		if (model->type != MOD_ALIAS || !model->meshes || !d3_mesh_game(model->name))
			continue;
		const char *ext = COM_FileExtension(model->name);
		if (Q_stricmp(ext, ".lwo") && Q_stricmp(ext, ".ase"))
			continue;
		if (MAT_FaceSplitSignature(model->name) == d3_split_sig[i])
			continue;

		char name[MAX_QPATH];
		Q_strlcpy(name, model->name, sizeof(name));
		const int sequence = model->registration_sequence;
		const model_class_t model_class = model->model_class;
		const int skin_base = model->skin_base;

		vkpt_vertex_buffer_invalidate_model_vbo(i);
		mod_trace_forget(model);
		if (model->light_mem)
			Z_Free(model->light_mem);
		MOD_FreeSwapLights(model);
		Hunk_Free(&model->hunk);
		memset(model, 0, sizeof(*model));
		Q_strlcpy(model->name, name, sizeof(model->name));
		model->registration_sequence = sequence;

		const int ret = MOD_LoadD3Mesh_RTX(model, NULL, 0, name);
		if (ret)
		{
			Com_EPrintf("%s: could not make it again with its split faces: %s\n", name, Q_ErrorString(ret));
			memset(model, 0, sizeof(*model));
			continue;
		}
		model->model_class = model_class;
		model->skin_base = skin_base;
		made++;
	}

	return made;
}

// Moller-Trumbore against a segment, with dir spanning the whole segment so the
// hit parameter comes out directly as a fraction in [0, 1].
static bool mod_trace_triangle(const vec3_t start, const vec3_t dir,
                               const vec3_t v0, const vec3_t v1, const vec3_t v2,
                               float *out_t, float *out_u, float *out_v)
{
    vec3_t e1, e2, pv, tv, qv;
    float det, inv_det, u, v, t;

    VectorSubtract(v1, v0, e1);
    VectorSubtract(v2, v0, e2);
    CrossProduct(dir, e2, pv);

    det = DotProduct(e1, pv);
    if (fabsf(det) < 1e-9f)
        return false;   // parallel, or a degenerate triangle

    inv_det = 1.f / det;

    VectorSubtract(start, v0, tv);
    u = DotProduct(tv, pv) * inv_det;
    if (u < 0.f || u > 1.f)
        return false;

    CrossProduct(tv, e1, qv);
    v = DotProduct(dir, qv) * inv_det;
    if (v < 0.f || u + v > 1.f)
        return false;

    t = DotProduct(e2, qv) * inv_det;
    if (t < 0.f || t > 1.f)
        return false;

    *out_t = t;
    *out_u = u;
    *out_v = v;
    return true;
}

bool MOD_TraceMesh_RTX(const model_t *model, const mod_pose_t *pose,
                       const vec3_t start, const vec3_t end,
                       mod_trace_result_t *out)
{
    mod_trace_pose_cache_t *c;
    vec3_t axis[3], local_start, local_end, dir, seg_mins, seg_maxs, normal;
    float scale, rcp_scale, best = 1.f;
    int best_tri = -1;
    float best_u = 0.f, best_v = 0.f;
    bool rotated;

    out->tested = false;
    if (!model || model->type != MOD_ALIAS || model->nummeshes <= 0)
        return false;

    int frame = pose->frame;
    if (model->iqmData && model->iqmData->num_frames)
        frame = (int)((unsigned)frame % model->iqmData->num_frames);
    else if (model->numframes > 0)
        frame = (int)((unsigned)frame % (unsigned)model->numframes);
    else
        return false;

    // World -> model space. The inverse of create_entity_matrix, which builds
    // its columns from AnglesToAxis and scales all three the same, so the
    // inverse rotation is RotatePoint against the same axis and the inverse
    // scale is one reciprocal.
    scale = (pose->scale != 0.f) ? pose->scale : 1.f;
    if (scale <= 0.f)
        return false;
    rcp_scale = 1.f / scale;

    VectorSubtract(start, pose->origin, local_start);
    VectorSubtract(end, pose->origin, local_end);

    rotated = !VectorEmpty(pose->angles);
    if (rotated) {
        AnglesToAxis(pose->angles, axis);
        RotatePoint(local_start, axis);
        RotatePoint(local_end, axis);
    }

    VectorScale(local_start, rcp_scale, local_start);
    VectorScale(local_end, rcp_scale, local_end);
    VectorSubtract(local_end, local_start, dir);

    for (int i = 0; i < 3; i++) {
        seg_mins[i] = min(local_start[i], local_end[i]);
        seg_maxs[i] = max(local_start[i], local_end[i]);
    }

    // An md2/md3 frame's box, before any posing: corpses and items are tested
    // with the client's generous boxes (cl_blood_skin), and most of those tests
    // end here. Skinned models have no frame boxes; theirs is the pose's, below.
    if (!model->iqmData && model->frames && frame < model->numframes) {
        const maliasframe_t *f = &model->frames[frame];
        for (int i = 0; i < 3; i++)
            if (seg_maxs[i] < f->bounds[0][i] - 1.f || seg_mins[i] > f->bounds[1][i] + 1.f)
                return false;
    }

    c = mod_trace_get_pose(model, frame);
    if (!c)
        return false;

    for (int i = 0; i < 3; i++)
        if (seg_maxs[i] < c->mins[i] || seg_mins[i] > c->maxs[i])
            return false;
    out->tested = true;

    for (int t = 0; t < c->numtris; t++) {
        const int *tri = c->tris[t];
        float hit_t, hit_u, hit_v;

        // The cheap reject, and the reason this is affordable at all.
        if (c->tri_maxs[t][0] < seg_mins[0] || c->tri_mins[t][0] > seg_maxs[0] ||
            c->tri_maxs[t][1] < seg_mins[1] || c->tri_mins[t][1] > seg_maxs[1] ||
            c->tri_maxs[t][2] < seg_mins[2] || c->tri_mins[t][2] > seg_maxs[2])
            continue;

        if (!mod_trace_triangle(local_start, dir,
                                c->positions[tri[0]], c->positions[tri[1]], c->positions[tri[2]],
                                &hit_t, &hit_u, &hit_v))
            continue;

        if (hit_t >= best)
            continue;

        // Front faces only: a droplet that started inside the body leaves
        // through the far side rather than sticking to the inside of the skin.
        VectorAdd(c->normals[tri[0]], c->normals[tri[1]], normal);
        VectorAdd(normal, c->normals[tri[2]], normal);
        if (DotProduct(dir, normal) >= 0.f)
            continue;

        best = hit_t;
        best_tri = t;
        best_u = hit_u;
        best_v = hit_v;
    }

    if (best_tri < 0)
        return false;

    // The interpolated normal, so a splat lies along a curved body rather than
    // faceting with the triangle it happened to land on.
    {
        const int *tri = c->tris[best_tri];
        const float w0 = 1.f - best_u - best_v;

        VectorScale(c->normals[tri[0]], w0, normal);
        VectorMA(normal, best_u, c->normals[tri[1]], normal);
        VectorMA(normal, best_v, c->normals[tri[2]], normal);

        if (VectorNormalize(normal) < 0.5f) {
            // Degenerate interpolation - fall back to the face.
            vec3_t e1, e2;
            VectorSubtract(c->positions[tri[1]], c->positions[tri[0]], e1);
            VectorSubtract(c->positions[tri[2]], c->positions[tri[0]], e2);
            CrossProduct(e1, e2, normal);
            if (VectorNormalize(normal) == 0.f)
                return false;
            if (DotProduct(dir, normal) > 0.f)
                VectorInverse(normal);
        }
    }

    // Where on the skin (cl_blood_skin): the texture coordinate at the hit, and
    // how far one world unit goes in texture space there - the triangle's texture
    // area over its world area, so a splat is the same size on any UV layout.
    {
        const int *tri = c->tris[best_tri];
        const float w0 = 1.f - best_u - best_v;
        vec3_t e1, e2, cross;

        for (int i = 0; i < 2; i++)
            out->st[i] = c->st[tri[0]][i] * w0 + c->st[tri[1]][i] * best_u + c->st[tri[2]][i] * best_v;

        VectorSubtract(c->positions[tri[1]], c->positions[tri[0]], e1);
        VectorSubtract(c->positions[tri[2]], c->positions[tri[0]], e2);
        CrossProduct(e1, e2, cross);
        const float world_area = VectorLength(cross) * scale * scale;
        const float s1 = c->st[tri[1]][0] - c->st[tri[0]][0], t1 = c->st[tri[1]][1] - c->st[tri[0]][1];
        const float s2 = c->st[tri[2]][0] - c->st[tri[0]][0], t2 = c->st[tri[2]][1] - c->st[tri[0]][1];
        const float st_area = fabsf(s1 * t2 - s2 * t1);
        out->st_per_unit = world_area > 1e-6f ? sqrtf(st_area / world_area) : 0.f;
        out->mesh = c->tri_mesh[best_tri];
    }

    // Model -> world. Uniform scale, so the normal needs the rotation only.
    if (rotated) {
        TransposeAxis(axis);
        RotatePoint(normal, axis);
    }

    VectorCopy(normal, out->normal);
    out->frac = best;
    return true;
}

// vim: shiftwidth=4 noexpandtab tabstop=4 cindent
