/*
Copyright (C) 2018 Tobias Zirr
Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.
Copyright (C) 2026 Q2RTX contributors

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
==============================================================================

LIGHT SAMPLING - draw a point on a light and get its solid-angle pdf.

Moved here VERBATIM out of light_lists.h.  Nothing changed in the move.

WHY IT IS ITS OWN HEADER: every one of these functions takes only the shading
point and the light, and NONE of them needs a surface normal or a BRDF.  That is
what makes them usable from a VOLUME, where there is no normal to give - the fog
passes need exactly this and nothing else from the direct-lighting path.

light_lists.h could not simply be included there: it also defines sample_lights(),
which reads the light_stats_bufers descriptor that the fog passes do not declare.
Splitting the reusable half out is cheaper than either duplicating it (a copy of
spotlight_falloff had already appeared in fog_medium.glsl and would have drifted)
or dragging the whole direct-lighting path into a compute shader that wants none
of it.

What stayed behind in light_lists.h is the IMPORTANCE half - projected_tri_area,
projected_sphere_area, projected_spotlight_area - because those do take a normal
and a phong lobe, and a volume needs a different weight entirely.

The includer must already have brought in:

    constants.h        (M_PI, DYNLIGHT_SPOT_EMISSION_PROFILE_*)
    utils.glsl         (sample_triangle, sample_disk, construct_ONB_frisvad)
    global_textures.h  (global_texture, for the spot emission profile texture)

==============================================================================
*/

#ifndef _LIGHT_SAMPLING_
#define _LIGHT_SAMPLING_

// x*x. brdf.glsl has a square() but that header is the whole BRDF library and
// the volumetric passes include none of it, so this file carries its own rather
// than making every includer take a dependency it does not otherwise want.
float ls_square(float x) { return x * x; }

mat3
project_triangle(mat3 positions, vec3 p)
{
	positions[0] = positions[0] - p;
	positions[1] = positions[1] - p;
	positions[2] = positions[2] - p;

	positions[0] = normalize(positions[0]);
	positions[1] = normalize(positions[1]);
	positions[2] = normalize(positions[2]);

	return positions;
}

// Emission of a spot light at an angle from its axis, given as the cosine of that
// angle. positions[1].yz carry the profile's parameters and mean different things
// per profile - see add_dlights(), which writes them.
float
spotlight_falloff(mat3 positions, float emission_profile, float cosTheta)
{
	if (emission_profile == DYNLIGHT_SPOT_EMISSION_PROFILE_AXIS_ANGLE_TEXTURE)
	{
		if (cosTheta < 0)
			return 0;

		const float totalWidth = positions[1].y;
		const uint texture_num = uint(positions[1].z);

		// Index by the angle rather than by its cosine: that spends more of the
		// texture on the middle of the beam, where the detail is.
		float tc = clamp(acos(cosTheta) / totalWidth, 0, 1);
		return global_texture(texture_num, vec2(tc, 0)).r;
	}

	const float cosTotalWidth = positions[1].y;
	const float cosFalloffStart = positions[1].z;

	if (cosTheta < cosTotalWidth)
		return 0;
	if (cosTheta > cosFalloffStart)
		return 1;

	float delta = (cosTheta - cosTotalWidth) / (cosFalloffStart - cosTotalWidth);
	return (delta * delta) * (delta * delta);
}

float pdf_area_to_solid_angle(float pdfA, float distance_, float cos_theta)
{
	return pdfA * ls_square(distance_) / cos_theta;
}

float get_triangle_pdfw(mat3 positions, vec3 sample_pos)
{
	vec3 normal = cross(positions[1] - positions[0], positions[2] - positions[0]);
	float normal_length = length(normal);
	float sample_pos_distance = length(sample_pos);

	// The samples should be more or less on the unit sphere. If they are much closer than
	// 1 unit away, this means the projected light is very large, and the surface is likely
	// on the light itself.
	float clamped_sample_pos_distance = max(sample_pos_distance, 0.1);

	if (normal_length > 0 && sample_pos_distance > 0)
	{
		float cos_theta = -dot(normal / normal_length, sample_pos / sample_pos_distance);
		return pdf_area_to_solid_angle(2.0 / normal_length, clamped_sample_pos_distance, cos_theta);
	}

	return 0;
}

vec3
sample_projected_triangle(vec3 p, mat3 positions, vec2 rnd, out vec3 light_normal, out float pdfw)
{
	light_normal = cross(positions[1] - positions[0], positions[2] - positions[0]);
	light_normal = normalize(light_normal);

	positions[0] = positions[0] - p;
	positions[1] = positions[1] - p;
	positions[2] = positions[2] - p;

	float o = dot(light_normal, positions[0]);

	positions[0] = normalize(positions[0]);
	positions[1] = normalize(positions[1]);
	positions[2] = normalize(positions[2]);

	vec3 direction = positions * sample_triangle(rnd);
	float dl = length(direction);

	// n (p + d * t - p[i]) == 0
	// -n (p - pi) / n d == o / n d == t
	vec3 lo = direction * (o / dot(light_normal, direction));

	pdfw = get_triangle_pdfw(positions, direction);

	return p + lo;
}

/*
EXACT SPHERICAL-TRIANGLE SAMPLING (pt_light_spherical_tri).

Upstream Q2RTX's sampler (Frank Richter, 2023), which ff3ec4ef replaced with the planar
projection above. The planar version samples the flat triangle spanned by the three
projected vertices and converts its area pdf to solid angle per sample, so the weight
of a sample changes across a large or close light - about 5x across a light covering
an octant of the hemisphere. This one is uniform in solid angle, so every sample of a
triangle carries the same weight.

Kept beside the planar functions rather than replacing them: ReSTIR DI and the fog
still call those, and their target functions were tuned against them.
*/

// Solid angle of a triangle whose vertices are already projected onto the unit sphere
// around the shading point. From "On the Measure of Solid Angles", F. Eriksson, 1990.
float spherical_triangle_area(vec3 A, vec3 B, vec3 C)
{
	return 2.0 * atan(abs(dot(A, cross(B, C))), 1.0 + dot(A, B) + dot(B, C) + dot(A, C));
}

// pdf per steradian of sample_spherical_triangle, for a triangle already projected with
// project_triangle(). Uniform, so it does not depend on where the sample landed.
float get_spherical_triangle_pdfw(mat3 projected_positions)
{
	float area = spherical_triangle_area(projected_positions[0], projected_positions[1], projected_positions[2]);
	return area > 0.0 ? 1.0 / area : 0.0;
}

/* Sample a triangle, projected to a unit sphere.
 *
 * The implementation is based on the algorithm described in:
 * James Arvo. 1995. Stratified sampling of spherical triangles.
 * Proceedings of the 22nd annual conference on Computer graphics and interactive techniques (SIGGRAPH '95).
 * Association for Computing Machinery, New York, NY, USA, 437-438.
 * https://doi.org/10.1145/218380.218500
 *
 * pdfw is 0 for a degenerate triangle; the caller must not use the sample then.
 */
vec3
sample_spherical_triangle(vec3 pt, mat3 positions, vec2 rnd, out vec3 light_normal, out float pdfw)
{
	light_normal = cross(positions[1] - positions[0], positions[2] - positions[0]);
	light_normal = normalize(light_normal);

	// Use surface point as origin
	positions[0] = positions[0] - pt;
	positions[1] = positions[1] - pt;
	positions[2] = positions[2] - pt;

	// Distance of triangle to origin
	float o = dot(light_normal, positions[0]);

	// Project triangle to unit sphere
	vec3 A = normalize(positions[0]);
	vec3 B = normalize(positions[1]);
	vec3 C = normalize(positions[2]);
	// Planes passing through two vertices and origin. They'll be used to obtain the angles.
	vec3 norm_AB = normalize(cross(A, B));
	vec3 norm_CA = normalize(cross(C, A));
	// Side of spherical triangle
	float cos_c = dot(A, B);
	// Angle at vertex A
	float cos_alpha = dot(norm_AB, -norm_CA);

	float area = spherical_triangle_area(A, B, C);

	// Use one random variable to select the new area.
	float new_area = rnd.x * area;

	float sin_alpha = sqrt(max(0.0, 1.0 - cos_alpha * cos_alpha)); // = sin(acos(cos_alpha))
	float sin_new_area = sin(new_area);
	float cos_new_area = cos(new_area);
	// Save the sine and cosine of the angle phi.
	float p = sin_new_area * cos_alpha - cos_new_area * sin_alpha;
	float q = cos_new_area * cos_alpha + sin_new_area * sin_alpha;

	// Compute the pair (u, v) that determines new_beta.
	float u = q - cos_alpha;
	float v = p + sin_alpha * cos_c;

	// Let cos_b be the cosine of the new edge length new_b.
	float cos_b = clamp(((v * q - u * p) * cos_alpha - v) / ((v * p + u * q) * sin_alpha), -1.0, 1.0);

	// Compute the third vertex of the sub-triangle.
	vec3 new_C = cos_b * A + sqrt(max(0.0, 1.0 - cos_b * cos_b)) * normalize(C - dot(C, A) * A);

	// Use the other random variable to select cos(phi).
	float z = 1.0 - rnd.y * (1.0 - dot(new_C, B));

	// Construct the corresponding point on the sphere.
	vec3 direction = z * B + sqrt(max(0.0, 1.0 - z * z)) * normalize(new_C - dot(new_C, B) * B);
	// ...which is also the direction!

	// Line-plane intersection
	vec3 lo = direction * (o / dot(light_normal, direction));

	// Since the solid angle is distributed uniformly, the PDF wrt to solid angle is simply:
	pdfw = area > 0.0 ? 1.0 / area : 0.0;

	// A sliver triangle or a sample on its edge can produce a NaN or Inf above. Report
	// no sample rather than hand the caller a non-finite light position.
	if (any(isnan(lo)) || any(isinf(lo)) || isnan(pdfw) || isinf(pdfw))
	{
		pdfw = 0.0;
		lo = positions[0];
	}

	return pt + lo;
}

/* A POINT INSIDE THE BALL (positions[1].y, transparency.c build_effect_lights;
   pt_fx_light_inside). Matt, 2026-12-07, the lost soul: its fire lights the
   room but "isn't really lighting up the face", and a higher light_factor
   lit the room far more than the face. The fire is lost_flame1/2 puffs from
   a joint in the middle of the skull, each a sphere as wide as its card (6.5
   to 30 units), so the face sits INSIDE 70-100% of them - and below, a point
   inside a sphere sampled the half facing it, whose surface faces away from
   it: no light at all. An effect's puff is a glowing ball of fire, not a
   shell, so a point inside one now sees the fire round it: a direction even
   over the whole sphere (1 / 4 in this file's measure, solid angle / pi), as
   bright as the fire the line crosses on its way out - t of the 2 r a line
   through the middle crosses, at the light's colour - times the weight the
   light carries (0 = as before: nothing). Every other sphere light carries 0.

   Second round, same day: the shell all round (no t / 2 r) lit the whole
   head as bright as the flames, the side away from the fire too ("too
   bright and other side of their face is lit up even though the fire is on
   the other side"; "I basically just want it around the fire"). With the
   fire along the line, a point deep in the flames is lit and one at the
   edge of a ball hardly; and build_effect_lights now makes the ball the
   size of the FLAME (its picture's share), not its card, which had swallowed
   the whole head from the joint. Offline (scratchpad lsmodel4.py, lost soul
   flying sideways): the side away from the fire 1/30 of what he saw, the
   fire's side lit; hovering, an even glow about 1/14 of it. The shadow ray
   goes to the middle of the line's fire. */
vec3
sample_projected_sphere(vec3 p, mat3 positions, vec2 rnd, out vec3 light_normal, out float pdfw)
{
	vec3 light_center = positions[0];
	vec3 position = light_center - p;
	float sphere_radius = positions[1].x;
	float dist = length(position);

	const float inside = positions[1].y;
	if (inside > 0 && dist < sphere_radius)
	{
		float z = 1 - 2 * rnd.x;
		float phi = 2 * M_PI * rnd.y;
		float s = sqrt(max(0, 1 - z * z));
		vec3 dir = vec3(s * cos(phi), s * sin(phi), z);
		// p + t dir on the sphere: |o + t dir| = r, o = p - centre, |o| < r
		vec3 o = -position;
		float b = dot(o, dir);
		float t = -b + sqrt(max(0, b * b - (dot(o, o) - sphere_radius * sphere_radius)));
		float fire = inside * t / (2 * sphere_radius);
		light_normal = -dir;
		pdfw = fire > 0 ? 0.25 / fire : 0;
		// never on p itself: the callers normalize the way there
		return p + dir * max(0.5 * t, 1e-3);
	}

	float rdist = 1.0 / dist;
	vec3 L = position * rdist;

	float projected_area = 2 * (1 - sqrt(max(0, 1 - ls_square(sphere_radius * rdist))));
	projected_area = min(projected_area, 2 * M_PI); //max solid angle
	pdfw = 1.0 / projected_area;

	mat3 onb = construct_ONB_frisvad(L);
	vec3 diskpt;
	diskpt.xy = sample_disk(rnd);
	diskpt.z = sqrt(max(0, 1 - diskpt.x * diskpt.x - diskpt.y * diskpt.y));

	vec3 position_light = light_center + (onb[0] * diskpt.x + onb[2] * diskpt.y - L * diskpt.z) * sphere_radius;

	light_normal = normalize(position_light - light_center);

	return position_light;
}

vec3
sample_projected_spotlight(vec3 p, mat3 positions, float emission_profile, vec2 rnd, out vec3 light_normal, out float pdfw)
{
	vec3 light_center = positions[0];
	float emitter_radius = positions[1].x;

	mat3 onb = construct_ONB_frisvad(positions[2]);
	// Emit light from a small disk around the origin
	vec2 diskpt = sample_disk(rnd);
	vec3 position_light = light_center + (onb[0] * diskpt.x + onb[2] * diskpt.y) * emitter_radius;

	vec3 c = position_light - p;
	float dist = length(c);
	float rdist = 1.0 / dist;
	vec3 L = c * rdist;

	// Direction from emission point to surface, in a basis where +Y is the spot direction
	vec3 L_l = -L * onb;
	float cosTheta = L_l.y; // cosine of angle to spot direction
	float falloff = spotlight_falloff(positions, emission_profile, cosTheta);

	float projected_area = 2 * falloff * ls_square(rdist);
	projected_area = min(projected_area, 2 * M_PI); //max solid angle
	pdfw = 1.0 / projected_area;

	light_normal = normalize(positions[2]);

	return position_light;
}

/* Moved here from light_lists.h 2026-12-13 (unchanged) so the fog can read it
   too: pt_fog_light_texel, fog_medium.glsl fog_shade_chosen. Needs global_ubo.h,
   vertex_buffer.h (light_buffer) and global_textures.h, which every includer has. */
/* PER-TEXEL LIGHT (pt_light_texel, global_ubo.h; Matt, 2026-12-03). The radiance
   of light `index` at `pos`, the point on its triangle a shadow ray goes to: the
   texel of its emissive map under that point, read as a hit reads it
   (correct_emissive: + EMISSIVE_TRANSFORM_BIAS, not below 0), times the scale
   vertex_buffer.c copy_light worked out - the light's colour over the mean texel
   that colour was made of. So a light panel's dark frame is dark and its strips
   bright, and the panel still sends out what it did. The light's own colour
   when it has no map to read (copy_light left index 0: dynamic lights, the sky,
   Quake III programs, stained glass, Doom 3 screens) or pt_light_texel is 0.

   Once per shading, for the sample the pick settled on. The pick keeps going by
   the colour (light_selection_mass, ReSTIR's target): still unbiased, as RTX
   Remix's NEE cache reads the texel at the point its learned pick chose - just
   noisier where one triangle mixes bright texels and dark, which
   pt_light_texel_blur trades back by reading a coarser mip. */
vec3
light_texel_color(uint index, LightPolygon light, vec3 pos)
{
	if (global_ubo.pt_light_texel == 0)
		return light.color;
	const vec4 p6 = light_buffer.light_polys[index * LIGHT_POLY_VEC4S + 6];
	const uint packed = floatBitsToUint(p6.w);
	const uint tex = packed >> 16;
	if (tex == 0u)
		return light.color;
	const vec4 p5 = light_buffer.light_polys[index * LIGHT_POLY_VEC4S + 5];

	// where the point is on the triangle, and so on the texture
	const vec3 e1 = light.positions[1] - light.positions[0];
	const vec3 e2 = light.positions[2] - light.positions[0];
	const vec3 d = pos - light.positions[0];
	const float d11 = dot(e1, e1), d12 = dot(e1, e2), d22 = dot(e2, e2);
	const float denom = d11 * d22 - d12 * d12;
	if (!(denom > 0.0))
		return light.color;
	const float d1 = dot(d, e1), d2 = dot(d, e2);
	const float b1 = clamp((d22 * d1 - d12 * d2) / denom, 0.0, 1.0);
	const float b2 = clamp((d11 * d2 - d12 * d1) / denom, 0.0, 1.0 - b1);
	const vec2 du1 = p5.zw - p5.xy;
	const vec2 du2 = p6.xy - p5.xy;
	const vec2 uv = p5.xy + du1 * b1 + du2 * b2;

	// pt_light_texel_blur: a read spanning that share of the triangle's width
	float lod = 0.0;
	const float blur = global_ubo.pt_light_texel_blur;
	if (blur > 0.0)
	{
		const vec2 size = vec2(global_textureSize(tex, 0));
		const vec2 a = du1 * size, b = du2 * size;
		const float texels = abs(a.x * b.y - a.y * b.x);   // twice its area, in texels
		lod = log2(max(blur * sqrt(texels), 1.0));
	}

	const vec3 texel = max(vec3(0), global_textureLod(tex, uv, lod).rgb + vec3(EMISSIVE_TRANSFORM_BIAS));
	const vec3 scale = vec3(unpackHalf2x16(floatBitsToUint(p6.z)), unpackHalf2x16(packed & 0xffffu).x);
	return texel * scale;
}

// DYNLIGHT_WINDOW, the light behind a tile of stained glass: its mass and its
// sampler (window_light_mass, sample_window_light), and the glass's own look.
// Needs vertex_buffer.h (get_material_info) and global_textures.h, which every
// includer of this file has by now.
#include "stained_glass.h"

#endif /*_LIGHT_SAMPLING_*/
