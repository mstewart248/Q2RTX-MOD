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

#include "vkpt.h"
#include "vk_util.h"
#include "DLSS.h"
#include "refresh/images.h"
#include "device_memory_allocator.h"

#include <assert.h>
#include <time.h>

#include "color.h"
#include "material.h"
#include "texture_mips.h"
#include "common/common.h"
#include "system/system.h"
#include "../stb/stb_image.h"
#include "../stb/stb_image_resize.h"
#include "../stb/stb_image_write.h"

#define MAX_RBUFFERS 16

typedef struct UnusedResources
{
	VkImage         images[MAX_RIMAGES];
	VkImageView     image_views[MAX_RIMAGES];
	VkImageView     image_views_mip0[MAX_RIMAGES];
	DeviceMemory    image_memory[MAX_RIMAGES];
	uint32_t        image_num;
	VkBuffer        buffers[MAX_RBUFFERS];
	VkDeviceMemory  buffer_memory[MAX_RBUFFERS];
	uint32_t        buffer_num;
} UnusedResources;

#define DESTROY_LATENCY (MAX_FRAMES_IN_FLIGHT * 4)

typedef struct TextureSystem
{
	UnusedResources unused_resources[DESTROY_LATENCY];
} TextureSystem;

static TextureSystem texture_system = { 0 };

static VkImage          tex_images     [MAX_RIMAGES] = { 0 };
static VkImageView      tex_image_views[MAX_RIMAGES] = { 0 };
static VkImageView      tex_image_views_mip0[MAX_RIMAGES] = { 0 };
static VkDeviceMemory   mem_blue_noise, mem_envmap;
static VkImage          img_blue_noise;
static VkImageView      imv_blue_noise;
static VkImage          img_envmap;
static VkImageView      imv_envmap;
static VkDescriptorPool desc_pool_textures;

static VkImage          tex_invalid_texture_image = VK_NULL_HANDLE;
static VkImageView      tex_invalid_texture_image_view = VK_NULL_HANDLE;
static DeviceMemory     tex_invalid_texture_image_memory = { 0 };

static VkDeviceMemory mem_images[NUM_VKPT_IMAGES];

static DeviceMemory            tex_image_memory[MAX_RIMAGES] = { 0 };
static VkBindImageMemoryInfo   tex_bind_image_info[MAX_RIMAGES] = { 0 };
static DeviceMemoryAllocator*  tex_device_memory_allocator = NULL;

// Resources for the normal map normalization pass that runs on texture upload
static VkDescriptorSetLayout   normalize_desc_set_layout = NULL;
static VkPipelineLayout        normalize_pipeline_layout = NULL;
static VkPipeline              normalize_pipeline = NULL;
static VkDescriptorSet         normalize_descriptor_sets[MAX_FRAMES_IN_FLIGHT] = { NULL };

// Array for tracking when the textures have been uploaded.
// On frame N (which is modulo MAX_FRAMES_IN_FLIGHT), a texture is uploaded, and that writes N into this array.
// At the same time, its storage image descriptor is created in normalize_descriptor_sets[N], and the texture
// is normalized using the normalize_pipeline. When vkpt_textures_end_registration() runs on the next frame
// with the same N, it sees the texture again, and deletes its descriptor from that descriptor set.
static uint32_t                tex_upload_frames[MAX_RIMAGES] = { 0 };

static int image_loading_dirty_flag = 0;
static uint8_t descriptor_set_dirty_flags[MAX_FRAMES_IN_FLIGHT] = { 0 }; // initialized in vkpt_textures_initialize

static const float megabyte = 1048576.0f;

extern cvar_t* cvar_pt_nearest;
extern cvar_t* cvar_pt_bilerp_chars;
extern cvar_t* cvar_pt_bilerp_pics;

void vkpt_textures_prefetch()
{
    char * buffer = NULL;
    char const * filename = "prefetch.txt";
    FS_LoadFile(filename, (void**)&buffer);
    if (buffer == NULL)
    {
        Com_EPrintf("Can't load '%s'\n", filename);
        return;
    }

    char const * ptr = buffer;
	char linebuf[MAX_QPATH];
	while (sgets(linebuf, sizeof(linebuf), &ptr))
	{
		char* line = strtok(linebuf, " \t\r\n");
		if (!line)
			continue;

		MAT_Find(line, IT_SKIN, IF_PERMANENT);
	}
    // Com_Printf("Loaded '%s'\n", filename);
    FS_FreeFile(buffer);
}

void vkpt_invalidate_texture_descriptors()
{
	for (int index = 0; index < MAX_FRAMES_IN_FLIGHT; index++)
		descriptor_set_dirty_flags[index] = 1;
}

static void textures_destroy_unused_set(uint32_t set_index)
{
	UnusedResources* unused_resources = texture_system.unused_resources + set_index;

	for (uint32_t i = 0; i < unused_resources->image_num; i++)
	{
		if (unused_resources->image_views[i] != VK_NULL_HANDLE)
			vkDestroyImageView(qvk.device, unused_resources->image_views[i], NULL);

		if (unused_resources->image_views_mip0[i] != VK_NULL_HANDLE)
			vkDestroyImageView(qvk.device, unused_resources->image_views_mip0[i], NULL);

		if(unused_resources->images[i] != VK_NULL_HANDLE)
		vkDestroyImage(qvk.device, unused_resources->images[i], NULL);

		if(unused_resources->image_memory[i].memory != VK_NULL_HANDLE)
		free_device_memory(tex_device_memory_allocator, &unused_resources->image_memory[i]);
	}
	unused_resources->image_num = 0;

	for (uint32_t i = 0; i < unused_resources->buffer_num; i++)
	{
		vkDestroyBuffer(qvk.device, unused_resources->buffers[i], NULL);
		vkFreeMemory(qvk.device, unused_resources->buffer_memory[i], NULL);
	}
	unused_resources->buffer_num = 0;
}

void vkpt_textures_destroy_unused()
{
	textures_destroy_unused_set((qvk.frame_counter) % DESTROY_LATENCY);
}

static void
destroy_envmap(void)
{
	if (imv_envmap != VK_NULL_HANDLE) {
		vkDestroyImageView(qvk.device, imv_envmap, NULL);
		imv_envmap = NULL;
	}
	if (img_envmap != VK_NULL_HANDLE) {
		vkDestroyImage(qvk.device, img_envmap, NULL);
		img_envmap = NULL;
	}
	if (mem_envmap != VK_NULL_HANDLE) {
		vkFreeMemory(qvk.device, mem_envmap, NULL);
		mem_envmap = VK_NULL_HANDLE;
	}
}

VkResult
vkpt_textures_upload_envmap(int w, int h, byte *data)
{
	vkpt_device_wait_idle();

	destroy_envmap();
	
	const int num_images = 6;
	size_t img_size = w * h * 4;

	BufferResource_t buf_img_upload;
	buffer_create(&buf_img_upload, img_size * num_images, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

	byte *envmap = (byte *) buffer_map(&buf_img_upload);
	memcpy(envmap, data, img_size * num_images);
	buffer_unmap(&buf_img_upload);
	envmap = NULL;

	VkImageCreateInfo img_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.extent = {
			.width  = w,
			.height = h,
			.depth  = 1,
		},
		.imageType             = VK_IMAGE_TYPE_2D,
		.format                = VK_FORMAT_R8G8B8A8_UNORM,
		.mipLevels             = 1,
		.arrayLayers           = num_images,
		.samples               = VK_SAMPLE_COUNT_1_BIT,
		.tiling                = VK_IMAGE_TILING_OPTIMAL,
		.usage                 = VK_IMAGE_USAGE_STORAGE_BIT
		                       | VK_IMAGE_USAGE_TRANSFER_DST_BIT
		                       | VK_IMAGE_USAGE_SAMPLED_BIT,
		.flags                 = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,
		.sharingMode           = VK_SHARING_MODE_EXCLUSIVE,
		.queueFamilyIndexCount = qvk.queue_idx_graphics,
		.initialLayout         = VK_IMAGE_LAYOUT_UNDEFINED,
	};

	_VK(vkCreateImage(qvk.device, &img_info, NULL, &img_envmap));
	ATTACH_LABEL_VARIABLE(img_envmap, IMAGE);

	VkMemoryRequirements mem_req;
	vkGetImageMemoryRequirements(qvk.device, img_envmap, &mem_req);
	assert(mem_req.size >= buf_img_upload.size);

	_VK(allocate_gpu_memory(mem_req, &mem_envmap));

	_VK(vkBindImageMemory(qvk.device, img_envmap, mem_envmap, 0));

	VkImageViewCreateInfo img_view_info = {
		.sType      = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.viewType   = VK_IMAGE_VIEW_TYPE_CUBE,
		.format     = VK_FORMAT_R8G8B8A8_UNORM,
		.image      = img_envmap,
		.subresourceRange = {
			.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel   = 0,
			.levelCount     = 1,
			.baseArrayLayer = 0,
			.layerCount     = num_images,
		},
		.components     = {
			VK_COMPONENT_SWIZZLE_R,
			VK_COMPONENT_SWIZZLE_G,
			VK_COMPONENT_SWIZZLE_B,
			VK_COMPONENT_SWIZZLE_A,
		},
	};
	_VK(vkCreateImageView(qvk.device, &img_view_info, NULL, &imv_envmap));
	ATTACH_LABEL_VARIABLE(imv_envmap, IMAGE_VIEW);

	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	for(int layer = 0; layer < num_images; layer++) {

		VkImageSubresourceRange subresource_range = {
			.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel   = 0,
			.levelCount     = 1,
			.baseArrayLayer = layer,
			.layerCount     = 1,
		};

		IMAGE_BARRIER(cmd_buf,
				.image            = img_envmap,
				.subresourceRange = subresource_range,
				.srcAccessMask    = 0,
				.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
				.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED,
				.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
		);

		VkBufferImageCopy cpy_info = {
			.bufferOffset = img_size * layer,
			.imageSubresource = { 
				.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
				.mipLevel       = 0,
				.baseArrayLayer = layer,
				.layerCount     = 1,
			},
			.imageOffset    = { 0, 0, 0 },
			.imageExtent    = { w, h, 1 }
		};
		vkCmdCopyBufferToImage(cmd_buf, buf_img_upload.buffer, img_envmap,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cpy_info);


		IMAGE_BARRIER(cmd_buf,
				.image            = img_envmap,
				.subresourceRange = subresource_range,
				.srcAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
				.dstAccessMask    = VK_ACCESS_SHADER_READ_BIT,
				.oldLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
				.newLayout        = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		);
	}

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, true);

	{
	VkDescriptorImageInfo desc_img_info = {
		.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		.imageView   = imv_envmap,
		.sampler     = qvk.tex_sampler,
	};

	VkWriteDescriptorSet s = {
		.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet          = qvk.desc_set_textures_even,
		.dstBinding      = BINDING_OFFSET_ENVMAP,
		.dstArrayElement = 0,
		.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		.descriptorCount = 1,
		.pImageInfo      = &desc_img_info,
	};

	vkUpdateDescriptorSets(qvk.device, 1, &s, 0, NULL);

	s.dstSet = qvk.desc_set_textures_odd;
	vkUpdateDescriptorSets(qvk.device, 1, &s, 0, NULL);
	}

	vkpt_queue_wait_idle(qvk.queue_graphics);

	buffer_destroy(&buf_img_upload);

	return VK_SUCCESS;
}

static VkResult
load_blue_noise(void)
{
	const int num_images = NUM_BLUE_NOISE_TEX / 4;
	const int res = BLUE_NOISE_RES;
	size_t img_size = res * res;
	size_t total_size = img_size * sizeof(uint16_t);

	BufferResource_t buf_img_upload;
	buffer_create(&buf_img_upload, total_size * NUM_BLUE_NOISE_TEX, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

	uint16_t *bn_tex = (uint16_t *) buffer_map(&buf_img_upload);

	for(int i = 0; i < num_images; i++) {
		int w, h, n;
		char buf[1024];

		snprintf(buf, sizeof buf, "blue_noise/%d_%d/HDR_RGBA_%04d.png", res, res, i);

		byte* filedata = 0;
		uint16_t *data = 0;
		int filelen = FS_LoadFile(buf, (void**)&filedata);

		if (filedata) {
			data = stbi_load_16_from_memory(filedata, (int)filelen, &w, &h, &n, 4);
			Z_Free(filedata);
		}

		if(!data) {
			Com_EPrintf("error loading blue noise tex %s\n", buf);
			buffer_unmap(&buf_img_upload);
			buffer_destroy(&buf_img_upload);
			return VK_ERROR_INITIALIZATION_FAILED;
		}

		/* loaded images are RGBA, want to upload as texture array though */
		for(int k = 0; k < 4; k++) {
			for(int j = 0; j < img_size; j++)
				bn_tex[(i * 4 + k) * img_size + j] = data[j * 4 + k];
		}

		stbi_image_free(data);
	}
	buffer_unmap(&buf_img_upload);
	bn_tex = NULL;

	VkImageCreateInfo img_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.extent = {
			.width  = BLUE_NOISE_RES,
			.height = BLUE_NOISE_RES,
			.depth  = 1,
		},
		.imageType             = VK_IMAGE_TYPE_2D,
		.format                = VK_FORMAT_R16_UNORM,
		.mipLevels             = 1,
		.arrayLayers           = NUM_BLUE_NOISE_TEX,
		.samples               = VK_SAMPLE_COUNT_1_BIT,
		.tiling                = VK_IMAGE_TILING_OPTIMAL,
		.usage                 = VK_IMAGE_USAGE_STORAGE_BIT
		                       | VK_IMAGE_USAGE_TRANSFER_DST_BIT
		                       | VK_IMAGE_USAGE_SAMPLED_BIT,
		.sharingMode           = VK_SHARING_MODE_EXCLUSIVE,
		.queueFamilyIndexCount = qvk.queue_idx_graphics,
		.initialLayout         = VK_IMAGE_LAYOUT_UNDEFINED,
	};

	_VK(vkCreateImage(qvk.device, &img_info, NULL, &img_blue_noise));
	ATTACH_LABEL_VARIABLE(img_blue_noise, IMAGE);

	VkMemoryRequirements mem_req;
	vkGetImageMemoryRequirements(qvk.device, img_blue_noise, &mem_req);
	assert(mem_req.size >= buf_img_upload.size);

	_VK(allocate_gpu_memory(mem_req, &mem_blue_noise));

	_VK(vkBindImageMemory(qvk.device, img_blue_noise, mem_blue_noise, 0));

	VkImageViewCreateInfo img_view_info = {
		.sType      = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.viewType   = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
		.format     = VK_FORMAT_R16_UNORM,
		.image      = img_blue_noise,
		.subresourceRange = {
			.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel   = 0,
			.levelCount     = 1,
			.baseArrayLayer = 0,
			.layerCount     = NUM_BLUE_NOISE_TEX,
		},
		.components     = {
			VK_COMPONENT_SWIZZLE_R,
			VK_COMPONENT_SWIZZLE_R,
			VK_COMPONENT_SWIZZLE_R,
			VK_COMPONENT_SWIZZLE_R,
		},
	};
	_VK(vkCreateImageView(qvk.device, &img_view_info, NULL, &imv_blue_noise));
	ATTACH_LABEL_VARIABLE(imv_blue_noise, IMAGE_VIEW);

	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	for(int layer = 0; layer < NUM_BLUE_NOISE_TEX; layer++) {

		VkImageSubresourceRange subresource_range = {
			.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel   = 0,
			.levelCount     = 1,
			.baseArrayLayer = layer,
			.layerCount     = 1,
		};

		IMAGE_BARRIER(cmd_buf,
				.image            = img_blue_noise,
				.subresourceRange = subresource_range,
				.srcAccessMask    = 0,
				.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
				.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED,
				.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
		);

		VkBufferImageCopy cpy_info = {
			.bufferOffset = total_size * layer,
			.imageSubresource = { 
				.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
				.mipLevel       = 0,
				.baseArrayLayer = layer,
				.layerCount     = 1,
			},
			.imageOffset    = { 0, 0, 0 },
			.imageExtent    = { BLUE_NOISE_RES, BLUE_NOISE_RES, 1 }
		};
		vkCmdCopyBufferToImage(cmd_buf, buf_img_upload.buffer, img_blue_noise,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cpy_info);


		IMAGE_BARRIER(cmd_buf,
				.image            = img_blue_noise,
				.subresourceRange = subresource_range,
				.srcAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
				.dstAccessMask    = VK_ACCESS_SHADER_READ_BIT,
				.oldLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
				.newLayout        = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		);
	}

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, true);
	
	VkDescriptorImageInfo desc_img_info = {
		.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		.imageView   = imv_blue_noise,
		.sampler     = qvk.tex_sampler,
	};

	VkWriteDescriptorSet s = {
		.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet          = qvk.desc_set_textures_even,
		.dstBinding      = BINDING_OFFSET_BLUE_NOISE,
		.dstArrayElement = 0,
		.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		.descriptorCount = 1,
		.pImageInfo      = &desc_img_info,
	};

	vkUpdateDescriptorSets(qvk.device, 1, &s, 0, NULL);

	s.dstSet = qvk.desc_set_textures_odd;
	vkUpdateDescriptorSets(qvk.device, 1, &s, 0, NULL);

	vkpt_queue_wait_idle(qvk.queue_graphics);

	buffer_destroy(&buf_img_upload);

	return VK_SUCCESS;
}

static int
get_num_miplevels(int w, int h)
{
	return 1 + log2(max(w, h));
}

/* A full mip chain costs 10 vkCmdBlitImage plus 20 barriers for a 1080p image, and a
   third again as much device memory. That is worth paying once for a wall texture and
   never for one that is replaced every frame and only ever sampled 1:1 - which is what
   a video frame is. IF_NO_MIPMAPS opts an image out. */
int
vkpt_image_num_miplevels(const image_t *q_img)
{
	if (q_img->flags & IF_NO_MIPMAPS)
		return 1;

	const int scale = vkpt_image_upload_scale(q_img);
	return get_num_miplevels(q_img->upload_width * scale, q_img->upload_height * scale);
}

/* A LOW-RESOLUTION MAP DRAWN NEAREST-NEIGHBOUR UPSCALED (Matt, 2026-11-25). With
   texture filtering, a 64 x 64 roughness or metallic map read up close ramps
   across each whole texel into the next, and a shine that is non-linear in it
   turns that ramp into a blurry, wrong-looking smear - while pt_nearest showed
   the same map exactly right. An N x N block per texel leaves the filter only a
   1/N-texel edge between them, and the mips below are the same picture again
   (2x and 4x exactly), so far away nothing changes. See image_t upload_scale. */
int
vkpt_image_upload_scale(const image_t *q_img)
{
	int scale = q_img->upload_scale;
	if (scale <= 1 || (q_img->flags & (IF_NO_MIPMAPS | IF_HEIGHT_MAP | IF_NORMAL_MAP)))
		return 1;
	scale = min(scale, VKPT_UPLOAD_SCALE_MAX);
	const int side = max(q_img->upload_width, q_img->upload_height);
	while (scale > 1 && side * scale > VKPT_UPLOAD_SCALE_MAX_SIDE)
		scale--;
	return max(scale, 1);
}

void
vkpt_image_expand_nearest(const byte *src, int w, int h, int bpp, int scale, byte *dst)
{
	if (scale <= 1)
	{
		memcpy(dst, src, (size_t)w * h * bpp);
		return;
	}
	const size_t row_bytes = (size_t)w * scale * bpp;
	for (int y = 0; y < h; y++)
	{
		// one row widened, then repeated down the block
		byte *row = dst + (size_t)y * scale * row_bytes;
		const byte *in = src + (size_t)y * w * bpp;
		byte *out = row;
		for (int x = 0; x < w; x++, in += bpp)
			for (int r = 0; r < scale; r++, out += bpp)
				memcpy(out, in, bpp);
		for (int r = 1; r < scale; r++)
			memcpy(row + r * row_bytes, row, row_bytes);
	}
}

/* POM HEIGHT MAPS GET A MIP CHAIN OF MAXIMUM HEIGHTS, NOT AVERAGES.

   The quadtree POM trace in path_tracer_rgen.h - a port of RTX Remix's
   pomTraceRay - treats each texel of mip N as a box that no texel beneath it rises
   above, and skips the whole box when the ray passes over it. The linear
   vkCmdBlitImage chain every other texture gets averages instead, and an averaged
   box is lower than its peaks, so rays would slip through them. Remix's texture
   tools build height mips with a max filter; this does the same, on the CPU, at
   upload. */
bool
vkpt_image_has_max_mips(const image_t *q_img)
{
	return (q_img->flags & IF_HEIGHT_MAP) && vkpt_image_num_miplevels(q_img) > 1;
}

static int
image_bytes_per_pixel(const image_t *q_img)
{
	return q_img->pixel_format == PF_R16_UNORM ? 2 : 4;
}

static size_t
mip_level_bytes(int wd, int ht, int bpp)
{
	// Each level starts on a 4-byte boundary in the staging buffer.
	return ((size_t)wd * ht * bpp + 3) & ~(size_t)3;
}

// Staging bytes an image needs: its device size, or a tightly packed max-mip chain
// if that is bigger.
static size_t
image_staging_size(const image_t *q_img, VkDeviceSize device_size)
{
	if (!vkpt_image_has_max_mips(q_img))
		return device_size;

	int bpp = image_bytes_per_pixel(q_img);
	int wd = q_img->upload_width;
	int ht = q_img->upload_height;
	size_t total = 0;
	for (int mip = 0; mip < vkpt_image_num_miplevels(q_img); mip++)
	{
		total += mip_level_bytes(wd, ht, bpp);
		wd = (wd > 1) ? (wd >> 1) : wd;
		ht = (ht > 1) ? (ht >> 1) : ht;
	}
	return max(total, (size_t)device_size);
}

// One level down: each texel takes the per-channel maximum of the 2x2 texels above
// it, plus the extra row or column an odd-sized level leaves over at its far edge.
void
vkpt_downsample_max(const byte *src, int wd, int ht, byte *dst, int nwd, int nht, int bpp)
{
	for (int y = 0; y < nht; y++)
	{
		int y0 = min(y * 2, ht - 1);
		int y1 = (y == nht - 1) ? ht - 1 : min(y * 2 + 1, ht - 1);

		for (int x = 0; x < nwd; x++)
		{
			int x0 = min(x * 2, wd - 1);
			int x1 = (x == nwd - 1) ? wd - 1 : min(x * 2 + 1, wd - 1);

			if (bpp == 2)
			{
				const uint16_t *s = (const uint16_t *)src;
				uint16_t m = 0;
				for (int sy = y0; sy <= y1; sy++)
					for (int sx = x0; sx <= x1; sx++)
						m = max(m, s[sy * wd + sx]);
				((uint16_t *)dst)[y * nwd + x] = m;
			}
			else
			{
				for (int c = 0; c < 4; c++)
				{
					byte m = 0;
					for (int sy = y0; sy <= y1; sy++)
						for (int sx = x0; sx <= x1; sx++)
							m = max(m, src[(sy * wd + sx) * 4 + c]);
					dst[(y * nwd + x) * 4 + c] = m;
				}
			}
		}
	}
}


/*
================
IMG_Load
================
*/

struct filterscratch_s
{
	int num_comps;
	int pad_left, pad_right;
	float *ptr;
};

static void filterscratch_init(struct filterscratch_s* scratch, unsigned kernel_size, int stripe_size, int num_comps)
{
	scratch->num_comps = num_comps;
	scratch->pad_left = kernel_size / 2;
	scratch->pad_right = kernel_size - scratch->pad_left - 1;
	int num_scratch_pixels = scratch->pad_left + stripe_size + scratch->pad_right;
	scratch->ptr = Z_Malloc(num_scratch_pixels * num_comps * sizeof(float));
}

static void filterscratch_free(struct filterscratch_s* scratch)
{
	Z_Free(scratch->ptr);
}

static void filterscratch_fill_from_float_image(struct filterscratch_s *scratch, float *current_stripe, int stripe_size, int element_stride)
{
	const int num_comps = scratch->num_comps;
	int src = -scratch->pad_left;
	float *dest_ptr = scratch->ptr;
	if ((stripe_size >= scratch->pad_left) && (stripe_size >= scratch->pad_right))
	{
		for (; src < 0; src++)
		{
			const float *src_data = current_stripe + (src + stripe_size) * element_stride * num_comps;
			memcpy(dest_ptr, src_data, num_comps * sizeof(float));
			dest_ptr += num_comps;
		}
		for (; src < stripe_size; src++)
		{
			const float *src_data = current_stripe + src * element_stride * num_comps;
			memcpy(dest_ptr, src_data, num_comps * sizeof(float));
			dest_ptr += num_comps;
		}
		for (; src < stripe_size + scratch->pad_right; src++)
		{
			const float *src_data = current_stripe + (src - stripe_size) * element_stride * num_comps;
			memcpy(dest_ptr, src_data, num_comps * sizeof(float));
			dest_ptr += num_comps;
		}
	}
	else
	{
		// The (probably) rarer case - filter kernel is larger than image
		while(src < 0)
			src += stripe_size;
		for (int i = 0; i < scratch->pad_left + stripe_size + scratch->pad_right; i++)
		{
			const float *src_data = current_stripe + src * element_stride * num_comps;
			memcpy(dest_ptr, src_data, num_comps * sizeof(float));
			dest_ptr += scratch->num_comps;
			src = (src + 1) % stripe_size;
		}
	}
}

/* Apply a (separable) filter along one dimension of an image.
 * Whether this is done along the X or Y dimension depends on the "stripe size"
 * and "stripe stride" options. See filter_image() for how to use it practically. */
static void filter_one_dimension_float(float* pixels, int num_comps,
									   const float kernel[], unsigned kernel_size,
									   int stripe_size, int num_stripes,
									   int stripe_stride, int element_stride)
{
	struct filterscratch_s scratch;
	filterscratch_init(&scratch, kernel_size, stripe_size, num_comps);
	float *current_stripe = pixels;
	float* values = alloca(num_comps * sizeof(float));
	for (int s = 0; s < num_stripes; s++)
	{
		// back up image data to scratch buffer
		filterscratch_fill_from_float_image(&scratch, current_stripe, stripe_size, element_stride);
		// filter the stripe
		for (int i = 0; i < stripe_size; i++)
		{
			memset(values, 0, num_comps * sizeof(float));
			for (int j = 0; j < kernel_size; j++)
			{
				float f = kernel[j];
				float *src_p = scratch.ptr + (i + j) * num_comps;
				for (int c = 0; c < num_comps; c++)
				{
					values[c] += f * src_p[c];
				}
			}
			memcpy(current_stripe + i * element_stride * num_comps, values, num_comps * sizeof(float));
		}
		current_stripe += stripe_stride * num_comps;
	}
	filterscratch_free(&scratch);
}

// Apply a (separable) filter to an image.
static void filter_float_image(float* pixels, int num_comps, const float kernel[], unsigned kernel_size, int width, int height)
{
	// Filter horizontally
	filter_one_dimension_float(pixels, num_comps, kernel, kernel_size, width, height, width, 1);
	// Filter vertically
	filter_one_dimension_float(pixels, num_comps, kernel, kernel_size, height, width, 1, width);
}

struct bilerp_s
{
	int current_output_row;
	float *current_input_data;
	float *next_input_data;
	float *output_data;
};

static void bilerp_init(struct bilerp_s* bilerp, int input_w)
{
	bilerp->current_output_row = -1;
	bilerp->current_input_data = IMG_AllocPixels(input_w * sizeof(float) * 3);
	bilerp->next_input_data = IMG_AllocPixels(input_w * sizeof(float) * 3);
	bilerp->output_data = IMG_AllocPixels(input_w * 2 * sizeof(float) * 3);
}

static void bilerp_free(struct bilerp_s* bilerp)
{
	Z_Free(bilerp->current_input_data);
	Z_Free(bilerp->next_input_data);
	Z_Free(bilerp->output_data);
}

static inline void _bilerp_get_next_output_line(struct bilerp_s *bilerp, const float** output_line, const float* next_input, int input_w)
{
	if(bilerp->current_output_row == -1) {
		memcpy(bilerp->next_input_data, next_input, input_w * sizeof(float) * 3);
		bilerp->current_output_row = 0;
	}

	if((bilerp->current_output_row & 1) == 0) {
		// Even output line: use input lines
		// Swap next_input_data into current_input_data
		float *tmp = bilerp->next_input_data;
		bilerp->next_input_data = bilerp->current_input_data;
		bilerp->current_input_data = tmp;
	} else {
		// Odd output line: interpolate between input lines
		memcpy(bilerp->next_input_data, next_input, input_w * sizeof(float) * 3);

		float *color_ptr = bilerp->current_input_data;
		float *next_color_ptr = bilerp->next_input_data;
		for (int x = 0; x < input_w; x++) {
			color_ptr[0] = (color_ptr[0] + next_color_ptr[0]) * 0.5f;
			color_ptr[1] = (color_ptr[1] + next_color_ptr[1]) * 0.5f;
			color_ptr[2] = (color_ptr[2] + next_color_ptr[2]) * 0.5f;
			color_ptr += 3;
			next_color_ptr += 3;
		}
	}

	float *out_ptr = bilerp->output_data;
	float color[3];
	const float* color_ptr = bilerp->current_input_data;
	for (int out_x = 0; out_x < input_w * 2 - 1; out_x++) {
		if((out_x & 1) == 0) {
			// Even output row: direct value
			memcpy(color, color_ptr, 3 * sizeof(float));
		} else {
			// Odd output row: interpolate between colors
			color_ptr += 3;
			color[0] = (color[0] + color_ptr[0]) * 0.5f;
			color[1] = (color[1] + color_ptr[1]) * 0.5f;
			color[2] = (color[2] + color_ptr[2]) * 0.5f;
		}
		memcpy(out_ptr, color, 3 * sizeof(float));
		out_ptr += 3;
	}

	// Last row: interpolate between last and first pixel
	color[0] = (color_ptr[0] + bilerp->current_input_data[0]) * 0.5f;
	color[1] = (color_ptr[1] + bilerp->current_input_data[1]) * 0.5f;
	color[2] = (color_ptr[2] + bilerp->current_input_data[2]) * 0.5f;
	memcpy(out_ptr, color, 3 * sizeof(float));

	*output_line = bilerp->output_data;

	bilerp->current_output_row++;
}

static inline void bilerp_get_next_output_line_from_rgb_f32(struct bilerp_s *bilerp, const float** output_line, const float* input_data, int input_w, int input_h)
{
	const float *next_input = NULL;
	if (bilerp->current_output_row == -1) {
		next_input = input_data;
	} else if ((bilerp->current_output_row & 1) != 0) {
		int in_y = (bilerp->current_output_row + 1) >> 1;
		// Wraparound last line
		if(in_y >= input_h)
			in_y = 0;
		next_input = input_data + in_y * input_w * 3;
	}
	_bilerp_get_next_output_line(bilerp, output_line, next_input, input_w);
}

// Fake an emissive texture from a diffuse texture by using pixels brighter than a certain amount
static void apply_fake_emissive_threshold(image_t *image, int bright_threshold_int)
{
	int w = image->upload_width;
	int h = image->upload_height;

	float *bright_mask = IMG_AllocPixels(w * h * sizeof(float));

	/* Extract "bright" pixels by choosing all those that have one component
	   larger than some threshold. */
	clamp(bright_threshold_int, 0, 255);
	byte bright_threshold = (byte)bright_threshold_int;

	float *current_bright_mask = bright_mask;
	byte *src_pixel = image->pix_data;
	float max_src_lum = 0;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float src_lum = LUMINANCE(decode_srgb(src_pixel[0]), decode_srgb(src_pixel[1]), decode_srgb(src_pixel[2]));
			byte max_comp = max(src_pixel[0], src_pixel[1]);
			max_comp = max(src_pixel[2], max_comp);
			if (max_comp < bright_threshold) {
				*current_bright_mask = 0;
			} else {
				*current_bright_mask = src_lum;
			}
			if (src_lum > max_src_lum)
				max_src_lum = src_lum;
			current_bright_mask++;
			src_pixel += 4;
		}
	}
	float src_lum_scale = max_src_lum > 0 ? 1.0f / max_src_lum : 1.0f;

	// Blur those "bright" pixels
	const float filter[] = { 0.0093f, 0.028002f, 0.065984f, 0.121703f, 0.175713f, 0.198596f, 0.175713f, 0.121703f, 0.065984f, 0.028002f, 0.0093f };
	filter_float_image(bright_mask, 1, filter, sizeof(filter) / sizeof(filter[0]), w, h);

	// Do a pass to find max luminance of bright_mask...
	current_bright_mask = bright_mask;
	float max_lum = 0;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float lum = *current_bright_mask;
			if (lum > max_lum)
				max_lum = lum;

			current_bright_mask++;
		}
	}
	// ...and use it to normalize max luminance to 1
	float lum_scale = max_lum > 0 ? 1.0f / max_lum : 1.0f;

	/* Combine blurred "bright" mask with original image (to retain some colorization).
	   Produce float output for upsampling pass */
	float *final = IMG_AllocPixels(w * h * 3 * sizeof(float));

	float *out_final = final;
	current_bright_mask = bright_mask;
	byte *current_img_pixel = image->pix_data;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			vec3_t color_img;
			color_img[0] = decode_srgb(current_img_pixel[0]);
			color_img[1] = decode_srgb(current_img_pixel[1]);
			color_img[2] = decode_srgb(current_img_pixel[2]);

			/* The formula for the "emissive" color is objectively weird,
			   but is subjectively suitable for typical "light" textures...
			   It keeps the "light" pixels but avoids bleeding from neighbouring
			   "other" pixels */
			float src_lum = LUMINANCE(color_img[0], color_img[1], color_img[2]);
			/* Normalize source luminance to increase resulting emissive intensity
			 * on textures that are relatively dark */
			src_lum *= src_lum_scale;
			src_lum *= src_lum;
			float scale = *current_bright_mask * src_lum * lum_scale;
			out_final[0] = color_img[0] * scale;
			out_final[1] = color_img[1] * scale;
			out_final[2] = color_img[2] * scale;

			out_final += 3;
			current_bright_mask++;
			current_img_pixel += 4;
		}
	}
	Z_Free(bright_mask);

	// Interpolate final image to 2x size, apply a mild filter, to have it look less blocky
	int width_2x = w * 2;
	int height_2x = h * 2;
	float *final_2x = IMG_AllocPixels(width_2x * height_2x * 3 * sizeof(float));

	struct bilerp_s bilerp_final;
	bilerp_init(&bilerp_final, w);
	float *out_final_2x = final_2x;
	for (int out_y = 0; out_y < height_2x; out_y++) {
		float *img_line;
		bilerp_get_next_output_line_from_rgb_f32(&bilerp_final, (const float**)&img_line, final, w, h);
		memcpy(out_final_2x, img_line, width_2x * 3 * sizeof(float));
		out_final_2x += width_2x * 3;
	}
	bilerp_free(&bilerp_final);
	Z_Free(final);

	const float filter_final[] = { 0.157731f, 0.684538f, 0.157731f };
	filter_float_image(final_2x, 3, filter_final, sizeof(filter_final) / sizeof(filter_final[0]), width_2x, height_2x);

	// Final -> SRGB
	int new_size = width_2x * height_2x * 4;
	Z_Free(image->pix_data);
	image->pix_data = IMG_AllocPixels(new_size);
	image->upload_width = width_2x;
	image->upload_height = height_2x;

	float* current_pixel = final_2x;
	byte *out_pixel = image->pix_data;
	for (int y = 0; y < height_2x; y++) {
		for (int x = 0; x < width_2x; x++) {
			out_pixel[0] = encode_srgb(current_pixel[0]);
			out_pixel[1] = encode_srgb(current_pixel[1]);
			out_pixel[2] = encode_srgb(current_pixel[2]);
			out_pixel[3] = 255;

			current_pixel += 3;
			out_pixel += 4;
		}
	}

	Z_Free(final_2x);
}

image_t *vkpt_fake_emissive_texture(image_t *image, int bright_threshold_int)
{
	if(!image)
		return NULL;

	if((image->upload_width == 1) && (image->upload_height == 1))
	{
		// Not much to do...
		return image;
	}

	// Construct a new name for the fake emissive image
	const char emissive_image_suffix[] = "*E.wal"; // 'fake' extension needed for image lookup logic
	char emissive_image_name[MAX_IMAGE_PATH];
	Q_strlcpy(emissive_image_name, image->name, sizeof(emissive_image_name));
	size_t pos = strlen(emissive_image_name) - 4;
	if (pos + sizeof(emissive_image_suffix) > sizeof(emissive_image_name))
		pos = sizeof(emissive_image_name) - sizeof(emissive_image_suffix);
	Q_strlcpy(emissive_image_name + pos, emissive_image_suffix, sizeof(emissive_image_name) - pos);

	// See if we previously created a fake emissive texture for the same base texture
	image_t *prev_image = IMG_FindExisting(emissive_image_name, image->type);
	if(prev_image != R_NOTEXTURE)
	{
		prev_image->registration_sequence = registration_sequence;
		return prev_image;
	}

	image_t *new_image = IMG_Clone(image, emissive_image_name);
	if(new_image == R_NOTEXTURE)
		return image;

	new_image->flags |= IF_FAKE_EMISSIVE | (clamp(bright_threshold_int, 0, 255) << IF_FAKE_EMISSIVE_THRESH_SHIFT);
	apply_fake_emissive_threshold(new_image, bright_threshold_int);

	return new_image;
}

/*
=================
vkpt_alpha_mask_texture

A mask image (texture_mask: white where the surface is, black where it is cut
away) made from an image's ALPHA channel, for Quake III's alpha-tested
shaders - grates, foliage, railings. The path tracer's mask reads RGB, and
Quake III keeps the cut-out in the colour texture's alpha, so the alpha is
copied into RGB of a clone named "<image>*M<func>.wal". Written as hard 0/255
so it does not matter whether the clone is uploaded as sRGB.

func is a Q3ALPHA_* value (common/q3shader.h). NULL if (image) has no pixels
left to read and no mask was made from it before. The mask's alpha_mask_empty
says no pixel passes - console/under in q3dm0, whose alpha is 0 all over, so
Quake III never drew it.
=================
*/
image_t *vkpt_alpha_mask_texture(image_t *image, int func)
{
	if (!image || image == R_NOTEXTURE)
		return NULL;

	/* GT0's name is not "*M1": that is the solid white metallic map
	   (vkpt_solid_texture "M1") a metal frame or chrome is given, and the two
	   were one image - whichever was made first found by name for the other.
	   RoE's McNeil wears glasses whose frame (mcneil/glasses_d, alphaTest 0.1:
	   GT0) is metal: its mask was the white metal map, nothing was cut, and the
	   frame card's black filled both lenses (Matt, 2026-12-13, 'mat print':
	   texture_mask and texture_metallic both glasses_d*M1.wal). Doom 3's
	   head02 frame cuts at 0.4 (GE128, "*M3") and never met it. The other
	   functions keep their names: saved .mat lines name "*M3" masks. */
	char mask_name[MAX_IMAGE_PATH];
	char suffix[12];
	if (func == 1)
		Q_strlcpy(suffix, "*MGT0.wal", sizeof(suffix));
	else
		Q_snprintf(suffix, sizeof(suffix), "*M%d.wal", func);

	Q_strlcpy(mask_name, image->name, sizeof(mask_name));
	char *dot = strrchr(mask_name, '.');
	if (dot && dot > strrchr(mask_name, '/'))
		*dot = 0;
	if (strlen(mask_name) + strlen(suffix) >= sizeof(mask_name))
		mask_name[sizeof(mask_name) - strlen(suffix) - 1] = 0;
	Q_strlcat(mask_name, suffix, sizeof(mask_name));

	// made at an earlier load: by now the colour image's pixels are uploaded and
	// gone, so this has to come before asking for them
	image_t *prev_image = IMG_FindExisting(mask_name, image->type);
	if (prev_image != R_NOTEXTURE)
	{
		prev_image->registration_sequence = registration_sequence;
		return prev_image;
	}

	if (!image->pix_data)
		return NULL;

	image_t *mask = IMG_Clone(image, mask_name);
	if (mask == R_NOTEXTURE || !mask->pix_data)
		return NULL;

	bool any_kept = false;
	byte *pixel = mask->pix_data;
	const int count = mask->upload_width * mask->upload_height;
	for (int i = 0; i < count; i++, pixel += 4)
	{
		byte a = pixel[3];
		bool keep;
		switch (func)
		{
		case 1:  keep = a > 0;    break;   // GT0
		case 2:  keep = a < 128;  break;   // LT128
		default: keep = a >= 128; break;   // GE128
		}
		pixel[0] = pixel[1] = pixel[2] = keep ? 255 : 0;
		pixel[3] = 255;
		any_kept |= keep;
	}
	mask->alpha_mask_empty = !any_kept;

	return mask;
}

/*
=================
vkpt_colour_mask_texture

A mask image like vkpt_alpha_mask_texture's, made from an image's COLOUR:
kept where its brightest channel is at least (threshold) of 255. For Quake
III's dark cut-outs (q3shader.c dark_cutout) - an image that darkens what is
behind it by its colour, so its white is the surface and its black is not
there (Team Arena's tree branches). A clone named "<image>*MC<threshold>.wal".
NULL as for vkpt_alpha_mask_texture.

A NEGATIVE threshold keeps the other end: an image multiplied over white,
whose white changes nothing and is not there (a Doom 3 eye's iris, material.c
apply_d3_eye). Its white - the darkest channel at least -threshold - goes
only where it reaches the image's edge through more white: what a ring of
colour closes round stays. Betruger's blind eye (bet2.tga) is a milky disc in
a dark rim; cut wherever it was white, its middle went and the eye's own
white showed through a ring (Matt, 2026-11-28: "It's supposed to look like
he's blind in that eye"). A clone named "<image>*MF<threshold>.wal".
=================
*/
image_t *vkpt_colour_mask_texture(image_t *image, int threshold)
{
	if (!image || image == R_NOTEXTURE)
		return NULL;

	char mask_name[MAX_IMAGE_PATH];
	char suffix[16];
	Q_snprintf(suffix, sizeof(suffix), threshold < 0 ? "*MF%d.wal" : "*MC%d.wal", threshold);

	Q_strlcpy(mask_name, image->name, sizeof(mask_name));
	char *dot = strrchr(mask_name, '.');
	if (dot && dot > strrchr(mask_name, '/'))
		*dot = 0;
	if (strlen(mask_name) + strlen(suffix) >= sizeof(mask_name))
		mask_name[sizeof(mask_name) - strlen(suffix) - 1] = 0;
	Q_strlcat(mask_name, suffix, sizeof(mask_name));

	image_t *prev_image = IMG_FindExisting(mask_name, image->type);
	if (prev_image != R_NOTEXTURE)
	{
		prev_image->registration_sequence = registration_sequence;
		return prev_image;
	}

	if (!image->pix_data)
		return NULL;

	image_t *mask = IMG_Clone(image, mask_name);
	if (mask == R_NOTEXTURE || !mask->pix_data)
		return NULL;

	bool any_kept = false;
	byte *pixel = mask->pix_data;
	const int w = mask->upload_width, h = mask->upload_height;
	const int count = w * h;

	// the white the image's edge reaches (a negative threshold): cut
	byte *cut = NULL;
	if (threshold < 0 && count > 0)
	{
		cut = Z_Mallocz(count);
		int *stack = Z_Malloc(sizeof(int) * count);
		int top = 0;
		const byte *pix = mask->pix_data;
#define IS_WHITE(i) (min(pix[(i) * 4], min(pix[(i) * 4 + 1], pix[(i) * 4 + 2])) >= -threshold)
		for (int i = 0; i < count; i++)
		{
			const int x = i % w, y = i / w;
			if ((x == 0 || y == 0 || x == w - 1 || y == h - 1) && IS_WHITE(i))
			{
				cut[i] = 1;
				stack[top++] = i;
			}
		}
		while (top > 0)
		{
			const int i = stack[--top];
			const int x = i % w, y = i / w;
			const int next[4] = { x > 0 ? i - 1 : -1, x < w - 1 ? i + 1 : -1, y > 0 ? i - w : -1, y < h - 1 ? i + w : -1 };
			for (int k = 0; k < 4; k++)
			{
				const int j = next[k];
				if (j >= 0 && !cut[j] && IS_WHITE(j))
				{
					cut[j] = 1;
					stack[top++] = j;
				}
			}
		}
#undef IS_WHITE
		Z_Free(stack);
	}

	for (int i = 0; i < count; i++, pixel += 4)
	{
		const int brightest = max(pixel[0], max(pixel[1], pixel[2]));
		const bool keep = cut ? !cut[i] : brightest >= threshold;
		pixel[0] = pixel[1] = pixel[2] = keep ? 255 : 0;
		pixel[3] = 255;
		any_kept |= keep;
	}
	mask->alpha_mask_empty = !any_kept;
	if (cut)
		Z_Free(cut);

	return mask;
}

/*
=================
vkpt_solid_texture

One colour all over, in a clone of (image) named "<image>*<tag>.wal": the
white base and the black roughness / white metallic maps of a Quake III
mirror (material.c, apply_q3_shader), where the material has no maps of its
own and would otherwise be pinned at roughness 1. NULL if (image) has no
pixels left to clone.
=================
*/
image_t *vkpt_solid_texture(image_t *image, const char *tag, byte r, byte g, byte b)
{
	// no pixels is fine when the stand-in was made at an earlier load:
	// vkpt_solid_texture_named looks for that first
	if (!image || image == R_NOTEXTURE)
		return NULL;

	char name[MAX_IMAGE_PATH];
	char suffix[16];
	Q_snprintf(suffix, sizeof(suffix), "*%s.wal", tag);

	Q_strlcpy(name, image->name, sizeof(name));
	char *dot = strrchr(name, '.');
	if (dot && dot > strrchr(name, '/'))
		*dot = 0;
	if (strlen(name) + strlen(suffix) >= sizeof(name))
		name[sizeof(name) - strlen(suffix) - 1] = 0;
	Q_strlcat(name, suffix, sizeof(name));

	return vkpt_solid_texture_named(image, image->type, name, r, g, b);
}

/*
=================
vkpt_solid_texture_named

The same, by its whole name: the one already made under (name), or a new one
cloned from (like) - any picture, as every pixel is painted over. A .mat entry
that names another material's stand-in, as `mat print` shows it
("...chrome_metal*M1.wal"), gets it from here (material.c, load_solid_by_name).
=================
*/
image_t *vkpt_solid_texture_named(image_t *like, imagetype_t type, const char *name, byte r, byte g, byte b)
{
	image_t *prev_image = IMG_FindExisting(name, like ? like->type : type);
	if (prev_image != R_NOTEXTURE)
	{
		prev_image->registration_sequence = registration_sequence;
		return prev_image;
	}

	if (!like || like == R_NOTEXTURE || !like->pix_data)
		return NULL;

	image_t *solid = IMG_Clone(like, name);
	if (solid == R_NOTEXTURE || !solid->pix_data)
		return NULL;

	byte *pixel = solid->pix_data;
	const int count = solid->upload_width * solid->upload_height;
	for (int i = 0; i < count; i++, pixel += 4)
	{
		pixel[0] = r;
		pixel[1] = g;
		pixel[2] = b;
		pixel[3] = 255;
	}

	return solid;
}

/*
=================
vkpt_tinted_texture

(image) with every texel's colour multiplied by (r, g, b) bytes / 255, in a
clone named "<image>*C<rrggbb>.wal": a Doom 3 glow in its light's colour
(material.c d3_glow_tint). Multiplied as stored (sRGB), as Doom 3 multiplied
on the screen. NULL if (image) has no pixels left to clone.
=================
*/
image_t *vkpt_tinted_texture(image_t *image, byte r, byte g, byte b)
{
	if (!image || image == R_NOTEXTURE)
		return NULL;

	char name[MAX_IMAGE_PATH];
	char suffix[16];
	Q_snprintf(suffix, sizeof(suffix), "*C%02x%02x%02x.wal", r, g, b);
	Q_strlcpy(name, image->name, sizeof(name));
	char *dot = strrchr(name, '.');
	if (dot && dot > strrchr(name, '/'))
		*dot = 0;
	if (strlen(name) + strlen(suffix) >= sizeof(name))
		name[sizeof(name) - strlen(suffix) - 1] = 0;
	Q_strlcat(name, suffix, sizeof(name));

	image_t *prev_image = IMG_FindExisting(name, image->type);
	if (prev_image != R_NOTEXTURE)
	{
		prev_image->registration_sequence = registration_sequence;
		return prev_image;
	}
	if (!image->pix_data)
		return NULL;

	image_t *tinted = IMG_Clone(image, name);
	if (tinted == R_NOTEXTURE || !tinted->pix_data)
		return NULL;

	const byte tint[3] = { r, g, b };
	byte *pixel = tinted->pix_data;
	const int count = tinted->upload_width * tinted->upload_height;
	for (int i = 0; i < count; i++, pixel += 4)
		for (int k = 0; k < 3; k++)
			pixel[k] = (byte)((pixel[k] * tint[k] + 127) / 255);

	return tinted;
}

/*
=================
vkpt_glow_core_texture

(image), a Doom 3 lamp's glow, with its halo taken off: texels under
(percent)% of its brightness fade out over the 15% below that, in a clone
named "<image>*G<pp>.wal" (material.c d3_glow_tint, pt_d3_glow_core). Doom 3
ADDED a fixture's glow image over the lit wall and soft-edged it past the lamp
to look like bloom; as an emissive that edge glows, a square round the lamp
(Matt, 2026-11-28: "Only the oval part of this should be emissive. the square
around it is wrong" - mars_city1's mcitya12_2 strips: 8 texels of ramp on
every side of the tube, over the dark frame). Its brightness is the 90th
percentile of its lit texels (Rec. 709 luma, as stored), so a few hot texels
do not make the lamp's body a halo. NULL if (image) has no pixels left, or
nothing under that to take off.
=================
*/
image_t *vkpt_glow_core_texture(image_t *image, byte percent)
{
	if (!image || image == R_NOTEXTURE || !percent)
		return NULL;

	char name[MAX_IMAGE_PATH];
	char suffix[16];
	Q_snprintf(suffix, sizeof(suffix), "*G%02x.wal", percent);
	Q_strlcpy(name, image->name, sizeof(name));
	char *dot = strrchr(name, '.');
	if (dot && dot > strrchr(name, '/'))
		*dot = 0;
	if (strlen(name) + strlen(suffix) >= sizeof(name))
		name[sizeof(name) - strlen(suffix) - 1] = 0;
	Q_strlcat(name, suffix, sizeof(name));

	image_t *prev_image = IMG_FindExisting(name, image->type);
	if (prev_image != R_NOTEXTURE)
	{
		prev_image->registration_sequence = registration_sequence;
		return prev_image;
	}
	if (!image->pix_data)
		return NULL;

	const int count = image->upload_width * image->upload_height;
	int hist[256] = { 0 };
	const byte *src = image->pix_data;
	for (int i = 0; i < count; i++, src += 4)
		hist[(54 * src[0] + 183 * src[1] + 19 * src[2] + 128) >> 8]++;
	int lit = 0;
	for (int l = 16; l < 256; l++)
		lit += hist[l];
	if (!lit)
		return NULL;
	int peak = 255;
	for (int l = 255, seen = 0; l >= 16; l--)
	{
		seen += hist[l];
		if (seen * 10 >= lit)
		{
			peak = l;
			break;
		}
	}
	const float hi = peak * (float)percent / 100.f, lo = max(0.f, hi - peak * 0.15f);
	int halo = 0;
	for (int l = 1; l < (int)hi && l < 256; l++)
		halo += hist[l];
	if (!halo)
		return NULL;

	image_t *core = IMG_Clone(image, name);
	if (core == R_NOTEXTURE || !core->pix_data)
		return NULL;

	byte *pixel = core->pix_data;
	for (int i = 0; i < count; i++, pixel += 4)
	{
		const int luma = (54 * pixel[0] + 183 * pixel[1] + 19 * pixel[2] + 128) >> 8;
		float t = hi > lo ? ((float)luma - lo) / (hi - lo) : (luma >= hi ? 1.f : 0.f);
		t = min(max(t, 0.f), 1.f);
		const float keep = t * t * (3.f - 2.f * t);
		for (int k = 0; k < 3; k++)
			pixel[k] = (byte)(pixel[k] * keep + 0.5f);
	}
	core->processing_complete = false;     // its light: what is left (vkpt_extract_emissive_texture_info)

	return core;
}

/*
=================
vkpt_recoloured_texture

(image) RECOLOURED: each texel's brightness (Rec. 709 luma, as stored) in the
colour (r, g, b) bytes / 255, mixed (share) / 255 of the way from the texel as
it was, in a clone named "<image>*R<rrggbb><ss>.wal" - a Doom 3 lamp in its
light's colour (material.c d3_glow_tint). A grey texel comes out as
vkpt_tinted_texture's; a yellow-white one under a cyan light cyan, where a
multiply made it green. NULL if (image) has no pixels left to clone.
=================
*/
image_t *vkpt_recoloured_texture(image_t *image, byte r, byte g, byte b, byte share)
{
	if (!image || image == R_NOTEXTURE)
		return NULL;

	char name[MAX_IMAGE_PATH];
	char suffix[20];
	Q_snprintf(suffix, sizeof(suffix), "*R%02x%02x%02x%02x.wal", r, g, b, share);
	Q_strlcpy(name, image->name, sizeof(name));
	char *dot = strrchr(name, '.');
	if (dot && dot > strrchr(name, '/'))
		*dot = 0;
	if (strlen(name) + strlen(suffix) >= sizeof(name))
		name[sizeof(name) - strlen(suffix) - 1] = 0;
	Q_strlcat(name, suffix, sizeof(name));

	image_t *prev_image = IMG_FindExisting(name, image->type);
	if (prev_image != R_NOTEXTURE)
	{
		prev_image->registration_sequence = registration_sequence;
		return prev_image;
	}
	if (!image->pix_data)
		return NULL;

	image_t *recoloured = IMG_Clone(image, name);
	if (recoloured == R_NOTEXTURE || !recoloured->pix_data)
		return NULL;

	const int tint[3] = { r, g, b };
	byte *pixel = recoloured->pix_data;
	const int count = recoloured->upload_width * recoloured->upload_height;
	for (int i = 0; i < count; i++, pixel += 4) {
		const int luma = (54 * pixel[0] + 183 * pixel[1] + 19 * pixel[2] + 128) >> 8;
		for (int k = 0; k < 3; k++) {
			const int target = (luma * tint[k] + 127) / 255;
			pixel[k] = (byte)(pixel[k] + ((target - pixel[k]) * share + (target >= pixel[k] ? 127 : -127)) / 255);
		}
	}

	return recoloured;
}

/*
=================
vkpt_fold_emissive_alpha

The rerelease masks its _glow emissive maps with the ALPHA channel and leaves
content in RGB everywhere else; Q2RTX expects the mask to be in RGB, with black
where nothing emits. Fold one into the other so the rest of the engine, and the
shader's sample_emissive_texture(), need know nothing about it.

Measured on models/monsters/soldier: rgb mean 28.3 with alpha mean 1.1, against
Q2RTX's own skin_light.tga at rgb mean 0.4. Without this the whole model emits.
=================
*/
void
vkpt_fold_emissive_alpha(image_t *image)
{
	if (!image || image->emissive_alpha_folded || !image->pix_data)
		return;

	byte *pixel = image->pix_data;
	const int count = image->upload_width * image->upload_height;

	for (int i = 0; i < count; i++, pixel += 4) {
		pixel[0] = (byte)((pixel[0] * pixel[3]) / 255);
		pixel[1] = (byte)((pixel[1] * pixel[3]) / 255);
		pixel[2] = (byte)((pixel[2] * pixel[3]) / 255);
	}

	image->emissive_alpha_folded = true;

	// any emissive statistics gathered before this are now stale
	image->processing_complete = false;
}

void
vkpt_extract_emissive_texture_info(image_t *image)
{
	int w = image->upload_width;
	int h = image->upload_height;

	byte* current_pixel = image->pix_data;
	vec3_t emissive_color;
	VectorClear(emissive_color);

	int min_x = w;
	int max_x = -1;
	int min_y = h;
	int max_y = -1;
	
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			if(current_pixel[0] + current_pixel[1] + current_pixel[2] > 0)
			{
				vec3_t color;
				color[0] = decode_srgb(current_pixel[0]);
				color[1] = decode_srgb(current_pixel[1]);
				color[2] = decode_srgb(current_pixel[2]);

				color[0] = max(0.f, color[0] + EMISSIVE_TRANSFORM_BIAS);
				color[1] = max(0.f, color[1] + EMISSIVE_TRANSFORM_BIAS);
				color[2] = max(0.f, color[2] + EMISSIVE_TRANSFORM_BIAS);

				VectorAdd(emissive_color, color, emissive_color);

				min_x = min(min_x, x);
				min_y = min(min_y, y);
				max_x = max(max_x, x);
				max_y = max(max_y, y);
			}
			
			current_pixel += 4;
		}
	}

	if (min_x <= max_x && min_y <= max_y)
	{
		float normalization = 1.f / (float)((max_x - min_x + 1) * (max_y - min_y + 1));
		VectorScale(emissive_color, normalization, image->light_color);
	}
	else
	{
		VectorSet(image->light_color, 0.f, 0.f, 0.f);
	}

	image->min_light_texcoord[0] = (float)min_x / (float)w;
	image->min_light_texcoord[1] = (float)min_y / (float)h;
	image->max_light_texcoord[0] = (float)(max_x + 1) / (float)w;
	image->max_light_texcoord[1] = (float)(max_y + 1) / (float)h;

	image->entire_texture_emissive = (min_x == 0) && (min_y == 0) && (max_x == w - 1) && (max_y == h - 1);

	image->processing_complete = true;
}

void
IMG_Load_RTX(image_t *image, byte *pic)
{
	image->pix_data = pic;
	image_loading_dirty_flag = 1;
}

// Hands an image's GPU texture to the delayed-destruction list - frames still in
// flight may be sampling it - and leaves its slot empty, for
// vkpt_textures_end_registration to fill again if the image has pixels.
static void retire_texture(uint32_t index)
{
	if (!tex_images[index])
		return;

	const uint32_t frame_index = (qvk.frame_counter + MAX_FRAMES_IN_FLIGHT + 1) % DESTROY_LATENCY;
	UnusedResources* unused_resources = texture_system.unused_resources + frame_index;

	const uint32_t unused_index = unused_resources->image_num++;

	unused_resources->images[unused_index] = tex_images[index];
	unused_resources->image_memory[unused_index] = tex_image_memory[index];
	unused_resources->image_views[unused_index] = tex_image_views[index];
	unused_resources->image_views_mip0[unused_index] = tex_image_views_mip0[index];

	tex_images[index] = VK_NULL_HANDLE;
	tex_image_views[index] = VK_NULL_HANDLE;
	tex_image_views_mip0[index] = VK_NULL_HANDLE;
	tex_upload_frames[index] = 0;

	vkpt_invalidate_texture_descriptors();
}

void
IMG_Unload_RTX(image_t *image)
{
	if(image->pix_data)
		Z_Free(image->pix_data);
	image->pix_data = NULL;

	retire_texture(image - r_images);
}

// Replaces (image)'s pixels with the file (filepath), in place: the slot, and
// with it the texture index that materials and uploaded geometry refer to, is
// kept. Exactly that file - not another format of the same name, which load_img
// would otherwise fall back to. Returns true if it was loaded.
//
// THE SEARCH PATH, THEN THE DISK. Matt, 2026-11-18, painting the Quake III
// guns' maps (baseq3/materialDev/models/weapons2/...) with the game open:
// "it's only reloading textures if I edit the material". The time check saw
// each save ('reload_textures machinegun_rough': "read 20:16:55, on disk
// 20:43:53"), but this read failed on every try and said nothing, while a
// fresh load of the same name worked. So a failed read now says why, and the
// file is then read straight from where FS_LastModified found it.
bool IMG_ReloadFrom(image_t *image, const char *filepath)
{
    image_t new_image;
    char    ospath[MAX_OSPATH];
    int     ret;

    memset(&new_image, 0, sizeof(new_image));
    ret = load_img(filepath, &new_image);
    if (ret == Q_ERR_SUCCESS && (!new_image.pix_data || FS_pathcmp(new_image.filepath, filepath)))
    {
        Com_WPrintf("Re-reading '%s': the search path gave '%s' instead\n",
                    filepath, new_image.filepath[0] ? new_image.filepath : "no pixels");
        Z_Free(new_image.pix_data);
        ret = Q_ERR(ENOENT);
    }
    else if (ret != Q_ERR_SUCCESS)
    {
        Com_WPrintf("Re-reading '%s' through the search path failed: %s\n", filepath, Q_ErrorString(ret));
    }

    if (ret != Q_ERR_SUCCESS)
    {
        if (FS_RealPath(filepath, 0, ospath, sizeof(ospath)) == FS_REALPATH_PACK)
            Com_WPrintf("  a pack has a copy that comes first: %s\n", ospath);
        if (FS_RealPath(filepath, FS_TYPE_REAL, ospath, sizeof(ospath)) != FS_REALPATH_DISK)
        {
            Com_WPrintf("  and there is no loose file of that name\n");
            return false;
        }
        ret = load_img_from_disk(ospath, filepath, &new_image);
        if (ret != Q_ERR_SUCCESS)
        {
            Com_WPrintf("  and %s could not be read either: %s\n", ospath, Q_ErrorString(ret));
            return false;
        }
        Com_Printf("  read it from %s instead\n", ospath);
    }

    uint64_t last_modifed = 0;
    FS_LastModified(filepath, &last_modifed);

    // (filepath) may be image->filepath itself
    if (filepath != image->filepath)
        Q_strlcpy(image->filepath, filepath, sizeof(image->filepath));

    Z_Free(image->pix_data);

    image->pix_data = new_image.pix_data;
    image->width = new_image.width;
    image->height = new_image.height;
    image->upload_width = new_image.upload_width;
    image->upload_height = new_image.upload_height;
    image->processing_complete = false;

    if (strstr(filepath, "_n."))
    {
        image->flags |= IF_NORMAL_MAP;
    }
    if (strstr(filepath, "_height."))
    {
        image->flags |= IF_HEIGHT_MAP;
    }
    if(image->flags & IF_FAKE_EMISSIVE)
    {
        apply_fake_emissive_threshold(image, (image->flags >> IF_FAKE_EMISSIVE_THRESH_SHIFT) & 0xff);
    }

    IMG_Load(image, new_image.pix_data);

    image->last_modified = last_modifed; // reset time stamp because load_img doesn't

    // vkpt_textures_end_registration recreates it next time a frame is drawn.
    // Not destroyed here: this runs from the console with frames in flight.
    retire_texture(image - r_images);

    Com_Printf("Reloaded '%s'\n", image->filepath);
    return true;
}

// Re-reads (image) from disk if its file was saved since it was loaded - see
// IMG_ReloadFrom. Loose files only: a file in a pak has no modification time.
// Returns true if it was reloaded.
//
// "Saved since" is a file time that DIFFERS from the one read, not only a later
// one: a file copied in over it (Explorer, a backup/ folder put back) keeps its
// own time, which can be older than the copy that was loaded.
bool IMG_ReloadIfModified(image_t *image)
{
    char const * filepath = image->filepath[0] ? image->filepath : image->name;

    uint64_t last_modifed;
    if (FS_LastModified(filepath, &last_modifed) != Q_ERR_SUCCESS)
        return false;

    if (last_modifed == image->last_modified)
        return false; // skip if file has not been modified since last read

    return IMG_ReloadFrom(image, filepath);
}

// 'mat author' (mat_author.c) changed (image)'s pixels in place: its GPU texture is
// made again from them, in the same slot, as after IMG_ReloadFrom. Both renderers:
// IMG_Load is D3D12's there (it drops its own texture), and retire_texture then
// finds no Vulkan one.
void IMG_PixelsEdited(image_t *image)
{
    if (!image || !image->pix_data)
        return;
    IMG_Load(image, image->pix_data);
    retire_texture(image - r_images);
}

/* R_UpdateRawImage (refresh.h): new pixels for a raw image the client registered,
   written over its own (IMG_PixelsEdited) - on D3D12 its texture rewritten in place
   (d3d12/textures.c EDITED IN PLACE), not made new. Doom 3's HUD picture changes
   ~47 times a second standing still (Matt, 2026-12-03: CPU spikes in mc_underground),
   and each change was a new 1280 x 960 image: on D3D12 a new texture resource and
   the old one released. False when the handle is no longer that image (a map's
   registration let it go, the slot given to another) or the size is not its own:
   the caller registers a new one. Both renderers. */
bool vkpt_update_raw_image(qhandle_t handle, const char *name, const byte *rgba, int width, int height)
{
    image_t *image = handle > 0 && name && rgba ? IMG_ForHandle(handle) : NULL;
    if (!image || image == R_NOTEXTURE || !image->pix_data || image->registration_sequence <= 0
        || strcmp(image->name, name) || image->upload_width != width || image->upload_height != height)
        return false;
    image->registration_sequence = registration_sequence;
    memcpy(image->pix_data, rgba, (size_t)width * height * 4);
    IMG_PixelsEdited(image);
    return true;
}

static const char *reload_time_string(uint64_t t, char *buf, size_t size)
{
    time_t tt = (time_t)t;
    struct tm *tm = t ? localtime(&tt) : NULL;
    if (!tm || !strftime(buf, size, "%m-%d %H:%M:%S", tm))
        Q_strlcpy(buf, "-", size);
    return buf;
}

static const char *reload_type_string(imagetype_t type)
{
    switch (type) {
    case IT_PIC:    return "pic";
    case IT_FONT:   return "font";
    case IT_SKIN:   return "skin";
    case IT_SPRITE: return "sprite";
    case IT_WALL:   return "wall";
    case IT_SKY:    return "sky";
    default:        return "?";
    }
}

/*
=================
IMG_ReloadModified

Re-reads every live texture whose file on disk was saved since it was read -
the textures of a material or a model edited in a paint program while the game
runs. (filter): only the ones whose path has that in it, each with a line
saying what was found, so a texture that does not come back can be told apart
from one that is not loaded, not a loose file, or not this file at all.
(force): re-read the filtered ones whatever their file's time says.

Returns how many were re-read.
=================
*/
int IMG_ReloadModified(const char *filter, bool force, bool verbose)
{
    int i, reloaded = 0, matched = 0;
    image_t *image;

    for (i = 1, image = r_images + 1; i < r_numImages; i++, image++)
    {
        if (!image->registration_sequence)
            continue;

        if (!filter && (image->type == IT_FONT || image->type == IT_PIC))
            continue;

        char const *filepath = image->filepath[0] ? image->filepath : image->name;

        if (filter && !Q_stristr(filepath, filter) && !Q_stristr(image->name, filter))
            continue;
        matched++;

        uint64_t on_disk = 0;
        const bool loose = FS_LastModified(filepath, &on_disk) == Q_ERR_SUCCESS;
        const bool changed = loose && on_disk != image->last_modified;

        bool done = false;
        if (changed || (force && loose))
            done = IMG_ReloadFrom(image, filepath);
        if (done)
            reloaded++;

        if (!verbose)
            continue;

        char read_at[32], disk_at[32], users[256];
        const char *outcome;
        if (!loose)
            outcome = "not a loose file (in a pak, or made in memory): nothing to re-read";
        else if (done)
            outcome = changed ? "saved since it was read: re-read" : "forced: re-read";
        else if (changed || force)
            outcome = "re-read FAILED (see above)";
        else
            outcome = "unchanged since it was read ('reload_textures force <name>' re-reads it anyway)";

        Com_Printf("  #%d %s %s%s%s\n      read %s, on disk %s - %s\n",
                   i, reload_type_string(image->type), filepath,
                   FS_pathcmp(filepath, image->name) ? " asked for as " : "",
                   FS_pathcmp(filepath, image->name) ? image->name : "",
                   reload_time_string(image->last_modified, read_at, sizeof(read_at)),
                   loose ? reload_time_string(on_disk, disk_at, sizeof(disk_at)) : "-",
                   outcome);
        if (MAT_ImageUsers(image, users, sizeof(users)))
            Com_Printf("      in material%s %s\n", strchr(users, ',') ? "s" : "", users);
        else
            Com_Printf("      in no loaded material's seven maps\n");
    }

    if (filter && verbose)
        MAT_ReportImages(filter);

    if (reloaded)
        MAT_ImagesReloaded();

    if (filter && verbose && !matched)
        Com_Printf("No loaded texture has '%s' in its path.\n", filter);

    return reloaded;
}

// reload_textures [force] [<part of a path>]
void IMG_ReloadAll(void)
{
    const char *filter = NULL;
    bool force = false;

    for (int a = 1; a < Cmd_Argc(); a++) {
        if (!Q_stricmp(Cmd_Argv(a), "force"))
            force = true;
        else
            filter = Cmd_Argv(a);
    }

    if (force && !filter) {
        Com_Printf("'reload_textures force' needs part of a path - e.g. 'reload_textures force doom_rough' - "
                   "re-reading every texture would take a long while.\n");
        return;
    }

    int reloaded = IMG_ReloadModified(filter, force, filter != NULL);
    Com_Printf("Reloaded %d texture%s\n", reloaded, reloaded == 1 ? "" : "s");
}

void create_invalid_texture(void)
{
	const VkImageCreateInfo image_create_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = VK_FORMAT_R8G8B8A8_UNORM,
		.extent = { 1, 1, 1 },
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
	};
	_VK(vkCreateImage(qvk.device, &image_create_info, NULL, &tex_invalid_texture_image));

	VkMemoryRequirements memory_requirements;
	vkGetImageMemoryRequirements(qvk.device, tex_invalid_texture_image, &memory_requirements);

	tex_invalid_texture_image_memory.alignment = memory_requirements.alignment;
	tex_invalid_texture_image_memory.size = memory_requirements.size;
	tex_invalid_texture_image_memory.memory_type = get_memory_type(memory_requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

	allocate_device_memory(tex_device_memory_allocator, &tex_invalid_texture_image_memory);

	_VK(vkBindImageMemory(qvk.device, tex_invalid_texture_image, tex_invalid_texture_image_memory.memory,
		tex_invalid_texture_image_memory.memory_offset));

	const VkImageSubresourceRange subresource_range = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
		.levelCount = 1,
		.layerCount = 1
	};

	const VkImageViewCreateInfo image_view_create_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.image = tex_invalid_texture_image,
		.viewType = VK_IMAGE_VIEW_TYPE_2D,
		.format = image_create_info.format,
		.subresourceRange = subresource_range
	};

	_VK(vkCreateImageView(qvk.device, &image_view_create_info, NULL, &tex_invalid_texture_image_view));

	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	IMAGE_BARRIER(cmd_buf,
		.image = tex_invalid_texture_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = 0,
		.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
	);

	const VkClearColorValue color = {
		.float32[0] = 1.0f,
		.float32[1] = 0.0f,
		.float32[2] = 1.0f,
		.float32[3] = 1.0f
	};
	const VkImageSubresourceRange range = subresource_range;
	vkCmdClearColorImage(cmd_buf, tex_invalid_texture_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);

	IMAGE_BARRIER(cmd_buf,
		.image = tex_invalid_texture_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
		.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL,
	);

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, true);

	vkpt_queue_wait_idle(qvk.queue_graphics);
}

void destroy_invalid_texture(void)
{
	vkDestroyImage(qvk.device, tex_invalid_texture_image, NULL);
	vkDestroyImageView(qvk.device, tex_invalid_texture_image_view, NULL);
	free_device_memory(tex_device_memory_allocator, &tex_invalid_texture_image_memory);
}

static void normalize_write_descriptor(uint32_t frame, uint32_t index, VkImageView image_view)
{
	VkDescriptorImageInfo image_info = {
		.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
		.imageView = image_view
	};

	VkWriteDescriptorSet write_info = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet = normalize_descriptor_sets[frame],
		.dstBinding = 0,
		.dstArrayElement = index,
		.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
		.descriptorCount = 1,
		.pImageInfo = &image_info
	};

	vkUpdateDescriptorSets(qvk.device, 1, &write_info, 0, NULL);
}

static void normalize_init(void)
{
	VkDescriptorSetLayoutBinding binding = {
		.binding = 0,
		.descriptorCount = MAX_RIMAGES,
		.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
		.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT
	};

	VkDescriptorSetLayoutCreateInfo dsl_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = 1,
		.pBindings = &binding
	};

	_VK(vkCreateDescriptorSetLayout(qvk.device, &dsl_info, NULL, &normalize_desc_set_layout));

	VkPushConstantRange push_range = {
		.size = sizeof(uint32_t),
		.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT
	};

	VkPipelineLayoutCreateInfo pl_info = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.setLayoutCount = 1,
		.pSetLayouts = &normalize_desc_set_layout,
		.pushConstantRangeCount = 1,
		.pPushConstantRanges = &push_range
	};

	_VK(vkCreatePipelineLayout(qvk.device, &pl_info, NULL, &normalize_pipeline_layout));

	VkComputePipelineCreateInfo pipeline_info = {
		.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
		.layout = normalize_pipeline_layout,
		.stage = SHADER_STAGE(QVK_MOD_NORMALIZE_NORMAL_MAP_COMP, VK_SHADER_STAGE_COMPUTE_BIT)
	};

	_VK(vkCreateComputePipelines(qvk.device, NULL, 1, &pipeline_info, NULL, &normalize_pipeline));

	VkDescriptorSetAllocateInfo alloc_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool = desc_pool_textures,
		.descriptorSetCount = 1,
		.pSetLayouts = &normalize_desc_set_layout
	};

	for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; frame++)
	{
		_VK(vkAllocateDescriptorSets(qvk.device, &alloc_info, &normalize_descriptor_sets[frame]));
		ATTACH_LABEL_VARIABLE(normalize_descriptor_sets[frame], DESCRIPTOR_SET);

		for (int i = 0; i < MAX_RIMAGES; i++)
		{
			normalize_write_descriptor(frame, i, tex_invalid_texture_image_view);
		}
	}
}

static void normalize_destroy(void)
{
	vkDestroyPipeline(qvk.device, normalize_pipeline, NULL);
	normalize_pipeline = NULL;

	vkDestroyPipelineLayout(qvk.device, normalize_pipeline_layout, NULL);
	normalize_pipeline_layout = NULL;

	vkDestroyDescriptorSetLayout(qvk.device, normalize_desc_set_layout, NULL);
	normalize_desc_set_layout = NULL;
	
	memset(normalize_descriptor_sets, 0, sizeof(normalize_descriptor_sets));
}

VkResult
vkpt_textures_initialize()
{
	vkpt_invalidate_texture_descriptors();
	memset(&texture_system, 0, sizeof(texture_system));

	tex_device_memory_allocator = create_device_memory_allocator(qvk.device);

	create_invalid_texture();

	VkSamplerCreateInfo sampler_info = {
		.sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter               = VK_FILTER_LINEAR,
		.minFilter               = VK_FILTER_LINEAR,
		.addressModeU            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
		.addressModeV            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
		.addressModeW            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
		.anisotropyEnable        = VK_TRUE,
		.maxAnisotropy           = 16,
		.borderColor             = VK_BORDER_COLOR_INT_OPAQUE_BLACK,
		.unnormalizedCoordinates = VK_FALSE,
		.mipmapMode              = VK_SAMPLER_MIPMAP_MODE_LINEAR,
		.minLod                  = 0.0f,
		.maxLod                  = 128.0f,
	};
	_VK(vkCreateSampler(qvk.device, &sampler_info, NULL, &qvk.tex_sampler));
	ATTACH_LABEL_VARIABLE(qvk.tex_sampler, SAMPLER);

	VkSamplerCreateInfo sampler_nearest_info = {
		.sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter               = VK_FILTER_NEAREST,
		.minFilter               = VK_FILTER_NEAREST,
		.addressModeU            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
		.addressModeV            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
		.addressModeW            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
		.anisotropyEnable        = VK_FALSE,
		.maxAnisotropy           = 16,
		.borderColor             = VK_BORDER_COLOR_INT_OPAQUE_BLACK,
		.unnormalizedCoordinates = VK_FALSE,
		.mipmapMode              = VK_SAMPLER_MIPMAP_MODE_NEAREST,
	};
	_VK(vkCreateSampler(qvk.device, &sampler_nearest_info, NULL, &qvk.tex_sampler_nearest));
	ATTACH_LABEL_VARIABLE(qvk.tex_sampler_nearest, SAMPLER);

	VkSamplerCreateInfo sampler_nearest_mipmap_aniso_info = {
		.sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter               = VK_FILTER_NEAREST,
		.minFilter               = VK_FILTER_LINEAR,
		.addressModeU            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
		.addressModeV            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
		.addressModeW            = VK_SAMPLER_ADDRESS_MODE_REPEAT,
		.anisotropyEnable        = VK_TRUE,
		.maxAnisotropy           = 16,
		.borderColor             = VK_BORDER_COLOR_INT_OPAQUE_BLACK,
		.unnormalizedCoordinates = VK_FALSE,
		.mipmapMode              = VK_SAMPLER_MIPMAP_MODE_LINEAR,
		.minLod                  = 0.0f,
		.maxLod                  = 128.0f,
	};
	_VK(vkCreateSampler(qvk.device, &sampler_nearest_mipmap_aniso_info, NULL, &qvk.tex_sampler_nearest_mipmap_aniso));
	ATTACH_LABEL_VARIABLE(qvk.tex_sampler_nearest_mipmap_aniso, SAMPLER);

	VkSamplerCreateInfo sampler_linear_clamp_info = {
		.sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.magFilter               = VK_FILTER_LINEAR,
		.minFilter               = VK_FILTER_LINEAR,
		.addressModeU            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeV            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.addressModeW            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
		.anisotropyEnable        = VK_FALSE,
		.maxAnisotropy           = 16,
		.borderColor             = VK_BORDER_COLOR_INT_OPAQUE_BLACK,
		.unnormalizedCoordinates = VK_FALSE,
		.mipmapMode              = VK_SAMPLER_MIPMAP_MODE_LINEAR,
	};
	_VK(vkCreateSampler(qvk.device, &sampler_linear_clamp_info, NULL, &qvk.tex_sampler_linear_clamp));
	ATTACH_LABEL_VARIABLE(qvk.tex_sampler_linear_clamp, SAMPLER);

	VkDescriptorSetLayoutBinding layout_bindings[] = {
		{
			.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = MAX_RIMAGES,
			.binding         = 0,
			.stageFlags      = VK_SHADER_STAGE_ALL,
		},
#define IMG_DO(_name, _binding, ...) \
		{ \
			.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, \
			.descriptorCount = 1, \
			.binding         = BINDING_OFFSET_IMAGES + _binding, \
			.stageFlags      = VK_SHADER_STAGE_ALL, \
		},
	LIST_IMAGES
	LIST_IMAGES_A_B
#undef IMG_DO
#define IMG_DO(_name, _binding, ...) \
		{ \
			.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, \
			.descriptorCount = 1, \
			.binding         = BINDING_OFFSET_TEXTURES + _binding, \
			.stageFlags      = VK_SHADER_STAGE_ALL, \
		},
	LIST_IMAGES
	LIST_IMAGES_A_B
#undef IMG_DO
		{
			.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding         = BINDING_OFFSET_BLUE_NOISE,
			.stageFlags      = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding         = BINDING_OFFSET_ENVMAP,
			.stageFlags      = VK_SHADER_STAGE_ALL,
		},
        {
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .binding = BINDING_OFFSET_PHYSICAL_SKY,
            .stageFlags = VK_SHADER_STAGE_ALL,
        },
        {
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .descriptorCount = 1,
            .binding = BINDING_OFFSET_PHYSICAL_SKY_IMG,
            .stageFlags = VK_SHADER_STAGE_ALL,
        },
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_SKY_TRANSMITTANCE,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_SKY_SCATTERING,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_SKY_IRRADIANCE,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_SKY_CLOUDS,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_TERRAIN_ALBEDO,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_TERRAIN_NORMALS,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_TERRAIN_DEPTH,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_TERRAIN_SHADOWMAP,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		/* NVIDIA Flow (flow.c): written by vkpt_flow_initialize, then every frame */
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_FLOW_DENSITY,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_FLOW_TABLE,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_FLOW_PARAMS,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_FLOW_LIGHTS,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_FLOW_OCCUPANCY,
			.stageFlags = VK_SHADER_STAGE_ALL,
		},
		{
			.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = 1,
			.binding = BINDING_OFFSET_FLOW_AMBIENT,
			.stageFlags = VK_SHADER_STAGE_ALL,
		}
	};

	VkDescriptorSetLayoutCreateInfo layout_info = {
		.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = LENGTH(layout_bindings),
		.pBindings    = layout_bindings,
	};

	_VK(vkCreateDescriptorSetLayout(qvk.device, &layout_info, NULL, &qvk.desc_set_layout_textures));
	ATTACH_LABEL_VARIABLE(qvk.desc_set_layout_textures, DESCRIPTOR_SET_LAYOUT);

	VkDescriptorPoolSize pool_sizes[] = {
		{
			.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
			.descriptorCount = MAX_FRAMES_IN_FLIGHT * (MAX_RIMAGES + 2 * NUM_VKPT_IMAGES) + 128,
		},
		{
			.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
			.descriptorCount = MAX_FRAMES_IN_FLIGHT * MAX_RIMAGES
		},
		{
			/* BINDING_OFFSET_FLOW_TABLE, _LIGHTS and _OCCUPANCY */
			.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.descriptorCount = MAX_FRAMES_IN_FLIGHT * 3
		},
		{
			/* BINDING_OFFSET_FLOW_PARAMS */
			.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
			.descriptorCount = MAX_FRAMES_IN_FLIGHT
		}
	};

	VkDescriptorPoolCreateInfo pool_info = {
		.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.poolSizeCount = LENGTH(pool_sizes),
		.pPoolSizes    = pool_sizes,
		.maxSets       = MAX_FRAMES_IN_FLIGHT * 2,
	};

	_VK(vkCreateDescriptorPool(qvk.device, &pool_info, NULL, &desc_pool_textures));
	ATTACH_LABEL_VARIABLE(desc_pool_textures, DESCRIPTOR_POOL);
	
	VkDescriptorSetAllocateInfo descriptor_set_alloc_info = {
		.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool     = desc_pool_textures,
		.descriptorSetCount = 1,
		.pSetLayouts        = &qvk.desc_set_layout_textures,
	};

	_VK(vkAllocateDescriptorSets(qvk.device, &descriptor_set_alloc_info, &qvk.desc_set_textures_even));
	_VK(vkAllocateDescriptorSets(qvk.device, &descriptor_set_alloc_info, &qvk.desc_set_textures_odd));

	ATTACH_LABEL_VARIABLE(qvk.desc_set_textures_even, DESCRIPTOR_SET);
	ATTACH_LABEL_VARIABLE(qvk.desc_set_textures_odd, DESCRIPTOR_SET);
	
	normalize_init();

	if(load_blue_noise() != VK_SUCCESS)
		return VK_ERROR_INITIALIZATION_FAILED;

	LOG_FUNC();
	return VK_SUCCESS;
}

static void
destroy_tex_images(void)
{
	for(int i = 0; i < MAX_RIMAGES; i++) {
		if(tex_image_views[i]) {
			vkDestroyImageView(qvk.device, tex_image_views[i], NULL);
			tex_image_views[i] = VK_NULL_HANDLE;
		}
		if (tex_image_views_mip0[i]) {
			vkDestroyImageView(qvk.device, tex_image_views_mip0[i], NULL);
			tex_image_views_mip0[i] = VK_NULL_HANDLE;
		}
		if(tex_images[i]) {
			vkDestroyImage(qvk.device, tex_images[i], NULL);
			tex_images[i] = VK_NULL_HANDLE;

			free_device_memory(tex_device_memory_allocator, &tex_image_memory[i]);
		}
	}

	for(uint32_t i = 0; i < DESTROY_LATENCY; i++) {
		textures_destroy_unused_set(i);
	}
}

VkResult
vkpt_textures_destroy()
{
	destroy_tex_images();
	vkDestroyDescriptorSetLayout(qvk.device, qvk.desc_set_layout_textures, NULL);
	vkDestroyDescriptorPool(qvk.device, desc_pool_textures, NULL);

	vkFreeMemory      (qvk.device, mem_blue_noise,      NULL);
	vkDestroyImage    (qvk.device, img_blue_noise,      NULL);
	vkDestroyImageView(qvk.device, imv_blue_noise,      NULL);
	vkDestroySampler  (qvk.device, qvk.tex_sampler, NULL);
	vkDestroySampler  (qvk.device, qvk.tex_sampler_nearest, NULL);
	vkDestroySampler  (qvk.device, qvk.tex_sampler_nearest_mipmap_aniso, NULL);
	vkDestroySampler  (qvk.device, qvk.tex_sampler_linear_clamp, NULL);

	destroy_envmap();
	destroy_invalid_texture();
	destroy_device_memory_allocator(tex_device_memory_allocator);
	tex_device_memory_allocator = NULL;

	normalize_destroy();

	LOG_FUNC();
	return VK_SUCCESS;
}

#ifdef VKPT_DEVICE_GROUPS
static VkMemoryAllocateFlagsInfo mem_alloc_flags_broadcast = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
		.flags = VK_MEMORY_ALLOCATE_DEVICE_MASK_BIT,
};
#endif

static VkFormat get_image_format(image_t *q_img)
{
	switch(q_img->pixel_format)
	{
	case PF_R8G8B8A8_UNORM:
		return q_img->is_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
	case PF_R16_UNORM:
		return VK_FORMAT_R16_UNORM;
	}
	assert(false);
	return VK_FORMAT_R8G8B8A8_UNORM;
}

VkResult
vkpt_textures_end_registration()
{
	if(!image_loading_dirty_flag)
		return VK_SUCCESS;
	image_loading_dirty_flag = 0;

	// a map load's: one line, to compare with the D3D12 renderer's (make_pending_textures)
	const unsigned textures_start = Sys_Milliseconds();

	VkImageCreateInfo img_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.extent = {
			.width  = 1337,
			.height = 1337,
			.depth  = 1
		},
		.imageType             = VK_IMAGE_TYPE_2D,
		.format                = VK_FORMAT_UNDEFINED,
		.mipLevels             = 1,
		.arrayLayers           = 1,
		.samples               = VK_SAMPLE_COUNT_1_BIT,
		.tiling                = VK_IMAGE_TILING_OPTIMAL,
		.usage                 = VK_IMAGE_USAGE_TRANSFER_DST_BIT
		                       | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
		                       | VK_IMAGE_USAGE_SAMPLED_BIT,
		.sharingMode           = VK_SHARING_MODE_EXCLUSIVE,
		.queueFamilyIndexCount = qvk.queue_idx_graphics,
		.initialLayout         = VK_IMAGE_LAYOUT_UNDEFINED,
	};

	VkImageViewCreateInfo img_view_info = {
		.sType      = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.viewType   = VK_IMAGE_VIEW_TYPE_2D,
		.format     = VK_FORMAT_UNDEFINED,
		.subresourceRange = {
			.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel   = 0,
			.levelCount     = 1,
			.baseArrayLayer = 0,
			.layerCount     = 1
		},
		.components     = {
			VK_COMPONENT_SWIZZLE_R,
			VK_COMPONENT_SWIZZLE_G,
			VK_COMPONENT_SWIZZLE_B,
			VK_COMPONENT_SWIZZLE_A
		},
	};

#ifdef VKPT_DEVICE_GROUPS
	if (qvk.device_count > 1) {
		mem_alloc_flags_broadcast.deviceMask = (1 << qvk.device_count) - 1;
	}
#endif

	// Phase 1: Create the new texture objects, count the memory required to upload them all.
	// Also, delete any storage image descriptors that may exist for previously uploaded textures.

	uint32_t new_image_num = 0;
	size_t   total_size = 0;
	for(int i = 0; i < MAX_RIMAGES; i++)
	{
		image_t *q_img = r_images + i;

		if (tex_upload_frames[i] == qvk.current_frame_index + 1)
		{
			normalize_write_descriptor(qvk.current_frame_index, i, tex_invalid_texture_image_view);
			tex_upload_frames[i] = 0;
		}

		if (tex_images[i] != VK_NULL_HANDLE || !q_img->registration_sequence || q_img->pix_data == NULL)
			continue;

		// a material's rough_scale & co: the texture is pix_data N times over (vkpt_image_upload_scale)
		img_info.extent.width = q_img->upload_width * vkpt_image_upload_scale(q_img);
		img_info.extent.height = q_img->upload_height * vkpt_image_upload_scale(q_img);
		img_info.mipLevels = vkpt_image_num_miplevels(q_img);
		img_info.format = get_image_format(q_img);
		if (!q_img->is_srgb)
			img_info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
		else
			img_info.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
		
		_VK(vkCreateImage(qvk.device, &img_info, NULL, tex_images + i));
		ATTACH_LABEL_VARIABLE_NAME(tex_images[i], IMAGE, q_img->name);

		tex_upload_frames[i] = qvk.current_frame_index + 1;

		VkMemoryRequirements mem_req;
		vkGetImageMemoryRequirements(qvk.device, tex_images[i], &mem_req);

		assert(!(mem_req.alignment & (mem_req.alignment - 1)));
		total_size += mem_req.alignment - 1;
		total_size &= ~(mem_req.alignment - 1);
		total_size += image_staging_size(q_img, mem_req.size);

		DeviceMemory* image_memory = tex_image_memory + i;
		image_memory->size = mem_req.size;
		image_memory->alignment = mem_req.alignment;
		image_memory->memory_type = get_memory_type(mem_req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

		DMAResult alloc_result = allocate_device_memory(tex_device_memory_allocator, image_memory);
		if (alloc_result != DMA_SUCCESS)
		{
			// named, so the next one says which texture and how big
			Com_Error(ERR_FATAL, "Failed to allocate GPU memory for game textures! (%s, %ux%u, %.1f MB)\n",
				q_img->name, img_info.extent.width, img_info.extent.height, mem_req.size / (1024.0 * 1024.0));
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;
		}

		VkBindImageMemoryInfo* bind_info = tex_bind_image_info + new_image_num;
		bind_info->sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO;
		bind_info->image = tex_images[i];
		bind_info->memory = image_memory->memory;
		bind_info->memoryOffset = image_memory->memory_offset;
		
		new_image_num++;
	}

	if (new_image_num == 0)
		return VK_SUCCESS;

	// Phase 2: Bind the image memory, create the views, create the storage image descriptors where appropriate.

	vkBindImageMemory2(qvk.device, new_image_num, tex_bind_image_info);
	
	for (int i = 0; i < MAX_RIMAGES; i++)
	{
		if (tex_upload_frames[i] != qvk.current_frame_index + 1)
			continue;

		image_t* q_img = r_images + i;
		
		int num_mip_levels = vkpt_image_num_miplevels(q_img);

		img_view_info.image = tex_images[i];
		img_view_info.subresourceRange.levelCount = num_mip_levels;
		img_view_info.format = get_image_format(q_img);
		_VK(vkCreateImageView(qvk.device, &img_view_info, NULL, tex_image_views + i));
		ATTACH_LABEL_VARIABLE(tex_image_views[i], IMAGE_VIEW);

		if (!q_img->is_srgb)
		{
			img_view_info.subresourceRange.levelCount = 1;
			_VK(vkCreateImageView(qvk.device, &img_view_info, NULL, tex_image_views_mip0 + i));
			ATTACH_LABEL_VARIABLE(tex_image_views_mip0[i], IMAGE_VIEW);

			normalize_write_descriptor(qvk.current_frame_index, i, tex_image_views_mip0[i]);
		}
	}

	// Phase 3: Upload the image data.

	BufferResource_t buf_img_upload;
	buffer_create(&buf_img_upload, total_size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	
	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	char *staging_buffer = buffer_map(&buf_img_upload);

	size_t offset = 0;
	for (int i = 0; i < MAX_RIMAGES; i++)
	{
		image_t *q_img = r_images + i;

		if (tex_upload_frames[i] != qvk.current_frame_index + 1)
			continue;
		
		int num_mip_levels = vkpt_image_num_miplevels(q_img);

		VkMemoryRequirements mem_req;
		vkGetImageMemoryRequirements(qvk.device, tex_images[i], &mem_req);

		assert(!(mem_req.alignment & (mem_req.alignment - 1)));
		offset += mem_req.alignment - 1;
		offset &= ~(mem_req.alignment - 1);

		// level 0 as uploaded: pix_data, N times over for a material's rough_scale & co
		const int upload_scale = vkpt_image_upload_scale(q_img);
		int wd = q_img->upload_width * upload_scale;
		int ht = q_img->upload_height * upload_scale;

		VkImageSubresourceRange subresource_range = {
			.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel   = 0,
			.levelCount     = num_mip_levels,
			.baseArrayLayer = 0,
			.layerCount     = 1
		};

		IMAGE_BARRIER(cmd_buf,
			.image            = tex_images[i],
			.subresourceRange = subresource_range,
			.srcAccessMask    = 0,
			.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
			.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED,
			.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
		);

		int bytes_per_pixel = image_bytes_per_pixel(q_img);
		if (upload_scale > 1)
			vkpt_image_expand_nearest(q_img->pix_data, q_img->upload_width, q_img->upload_height,
				bytes_per_pixel, upload_scale, (byte *)staging_buffer + offset);
		else
			memcpy(staging_buffer + offset, q_img->pix_data, wd * ht * bytes_per_pixel);

		VkBufferImageCopy cpy_info[32] = { {
			.bufferOffset = offset,
			.imageSubresource = { 
				.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
				.mipLevel       = 0,
				.baseArrayLayer = 0,
				.layerCount     = 1,
			},
			.imageOffset    = { 0, 0, 0 },
			.imageExtent    = { wd, ht, 1 }
		} };
		uint32_t num_regions = 1;

		// Height maps: every level comes from here, max-filtered (see vkpt_image_has_max_mips).
		// Levels are built in system memory - the staging buffer is write-combined and
		// slow to read back - and each is copied in as its own region.
		bool max_mips = vkpt_image_has_max_mips(q_img);
		if (max_mips)
		{
			assert(num_mip_levels <= (int)q_countof(cpy_info));
			int lwd = wd, lht = ht;
			size_t level_offset = offset;
			const byte *prev_level = q_img->pix_data;
			byte *scratch[2] = {
				Z_Malloc(mip_level_bytes(max(wd >> 1, 1), max(ht >> 1, 1), bytes_per_pixel)),
				Z_Malloc(mip_level_bytes(max(wd >> 2, 1), max(ht >> 2, 1), bytes_per_pixel)),
			};

			for (int mip = 1; mip < num_mip_levels; mip++)
			{
				int nwd = (lwd > 1) ? (lwd >> 1) : lwd;
				int nht = (lht > 1) ? (lht >> 1) : lht;
				byte *level = scratch[(mip - 1) & 1];

				vkpt_downsample_max(prev_level, lwd, lht, level, nwd, nht, bytes_per_pixel);

				level_offset += mip_level_bytes(lwd, lht, bytes_per_pixel);
				memcpy(staging_buffer + level_offset, level, (size_t)nwd * nht * bytes_per_pixel);

				cpy_info[num_regions++] = (VkBufferImageCopy) {
					.bufferOffset = level_offset,
					.imageSubresource = {
						.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
						.mipLevel       = mip,
						.baseArrayLayer = 0,
						.layerCount     = 1,
					},
					.imageOffset    = { 0, 0, 0 },
					.imageExtent    = { nwd, nht, 1 }
				};

				prev_level = level;
				lwd = nwd;
				lht = nht;
			}

			Z_Free(scratch[0]);
			Z_Free(scratch[1]);
		}

		vkCmdCopyBufferToImage(cmd_buf, buf_img_upload.buffer, tex_images[i],
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, num_regions, cpy_info);

		// Transition mip 0 to VK_IMAGE_LAYOUT_GENERAL for use in the next command list.
		// A height map's chain is complete already, so all of it goes straight to
		// shader reads and phase 4 leaves it alone.

		subresource_range.baseMipLevel = 0;
		subresource_range.levelCount = max_mips ? num_mip_levels : 1;

		IMAGE_BARRIER(cmd_buf,
			.image = tex_images[i],
			.subresourceRange = subresource_range,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
			.dstAccessMask = max_mips ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL
		);

		offset += image_staging_size(q_img, mem_req.size);
	}

	buffer_unmap(&buf_img_upload);
	staging_buffer = NULL;

	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, true);

	// Phase 4: Process the normal maps using a compute shader, generate mipmaps.
	// This phase executes in a separate command buffer because Vulkan thinks that
	// the normalization pass may access all descriptors in the set, even those which
	// are not yet transitioned from LAYOUT_UNDEFINED to LAYOUT_GENERAL. So the
	// transitions happen in the previous phase command buffer.

	cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	for (int i = 0; i < MAX_RIMAGES; i++)
	{
		image_t* q_img = r_images + i;

		if (tex_upload_frames[i] != qvk.current_frame_index + 1)
			continue;

		VkImageSubresourceRange subresource_range = {
			.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel = 0,
			.levelCount = 1,
			.baseArrayLayer = 0,
			.layerCount = 1
		};

		// Height maps uploaded their whole max-filtered chain in phase 3.
		if (vkpt_image_has_max_mips(q_img))
			continue;

		bool normalize = (q_img->flags & IF_NORMAL_MAP) && !q_img->is_srgb;

		if (normalize)
		{
			vkCmdBindPipeline(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, normalize_pipeline);

			vkCmdBindDescriptorSets(cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, normalize_pipeline_layout,
				0, 1, &normalize_descriptor_sets[qvk.current_frame_index], 0, NULL);

			// Push constant: image index.
			vkCmdPushConstants(cmd_buf, normalize_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t), &i);

			vkCmdDispatch(cmd_buf,
				(q_img->upload_width + 15) / 16,
				(q_img->upload_height + 15) / 16, 1);
		}

		int num_mip_levels = vkpt_image_num_miplevels(q_img);

		// the texture's own size: N times pix_data's for a material's rough_scale & co
		// (never a normal map, so the dispatch above is pix_data's size)
		int wd = q_img->upload_width * vkpt_image_upload_scale(q_img);
		int ht = q_img->upload_height * vkpt_image_upload_scale(q_img);
		
		for (int mip = 1; mip < num_mip_levels; mip++) 
		{
			subresource_range.baseMipLevel = mip - 1;
			
			IMAGE_BARRIER(cmd_buf,
				.image = tex_images[i],
				.subresourceRange = subresource_range,
				.srcAccessMask = (normalize && mip == 1) ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT,
				.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
				.oldLayout = (mip == 1) ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
				.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			);
			
			int nwd = (wd > 1) ? (wd >> 1) : wd;
			int nht = (ht > 1) ? (ht >> 1) : ht;

			VkImageBlit region = {
				.srcSubresource = {
					.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
					.mipLevel = mip - 1,
					.baseArrayLayer = 0,
					.layerCount = 1
				},
				.srcOffsets = { 
					{ 0, 0, 0 }, 
					{ wd, ht, 1 } },

				.dstSubresource = {
					.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
					.mipLevel = mip,
					.baseArrayLayer = 0,
					.layerCount = 1
				},
				.dstOffsets = { 
					{ 0, 0, 0 }, 
					{ nwd, nht, 1 } }
			};

			vkCmdBlitImage(
				cmd_buf, 
				tex_images[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 
				tex_images[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 
				1, &region, 
				VK_FILTER_LINEAR);
			
			IMAGE_BARRIER(cmd_buf,
				.image = tex_images[i],
				.subresourceRange = subresource_range,
				.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
				.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
				.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
				.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);

			wd = nwd;
			ht = nht;
		}

		subresource_range.baseMipLevel = num_mip_levels - 1;

		if (num_mip_levels == 1)
		{
			/* With no mip chain the loop above never ran, so mip 0 is still in the
			   GENERAL layout phase 3 left it in - claiming TRANSFER_DST_OPTIMAL here
			   would be a lie about the current layout. All that is needed is to make
			   the copy (or the normalize) visible to shader reads. */
			IMAGE_BARRIER(cmd_buf,
				.image = tex_images[i],
				.subresourceRange = subresource_range,
				.srcAccessMask = normalize ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT,
				.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
				.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
				.newLayout = VK_IMAGE_LAYOUT_GENERAL,
				);
		}
		else
		{
			/* THE LAST MIP IS A BLIT DESTINATION, NOT A BLIT SOURCE.

			   Every level the loop above finished with was transitioned out of
			   TRANSFER_SRC_OPTIMAL after being READ as the source of the next
			   blit, and TRANSFER_READ is the right source access for those. The
			   bottom level is the one the loop never reads: it is written by the
			   final vkCmdBlitImage and left in TRANSFER_DST_OPTIMAL, which the
			   oldLayout here already says.

			   Naming TRANSFER_READ meant this layout transition was not ordered
			   against the write that produced the contents it transitions, and
			   validation reported exactly that:

			     vkCmdPipelineBarrier(): WRITE_AFTER_WRITE hazard detected ...
			     performs image layout transition ... previously written by
			     vkCmdBlitImage ... prior write (VK_ACCESS_2_TRANSFER_WRITE_BIT)
			     at VK_PIPELINE_STAGE_2_BLIT_BIT.

			   A layout transition is itself a write, so the hazard is real: the
			   transition may reorganise the image while the blit's own write is
			   still in flight, and the visible result is a corrupt bottom mip on
			   whichever textures lose the race. ALL_COMMANDS in the stage mask
			   does not save it - the stage mask says WHEN, the access mask says
			   WHAT, and an access that is not named is not waited for. */
			IMAGE_BARRIER(cmd_buf,
				.image = tex_images[i],
				.subresourceRange = subresource_range,
				.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
				.dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
				.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
				.newLayout = VK_IMAGE_LAYOUT_GENERAL,
				);
		}
	}
	
	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, true);

	// Schedule the upload buffer for delayed destruction.

	const uint32_t destroy_frame_index = (qvk.frame_counter + MAX_FRAMES_IN_FLIGHT) % DESTROY_LATENCY;
	UnusedResources* unused_resources = texture_system.unused_resources + destroy_frame_index;

	const uint32_t unused_index = unused_resources->buffer_num++;
	unused_resources->buffers[unused_index] = buf_img_upload.buffer;
	unused_resources->buffer_memory[unused_index] = buf_img_upload.memory;

	vkpt_invalidate_texture_descriptors();

	if (new_image_num >= 64) {
		Com_Printf("Vulkan: %u textures made in %u ms\n", new_image_num, Sys_Milliseconds() - textures_start);
		Com_LoadMark("textures");
	}

	size_t texture_memory_allocated, texture_memory_used;
	get_device_malloc_stats(tex_device_memory_allocator, &texture_memory_allocated, &texture_memory_used);
	Com_DPrintf("Texture pool: using %.2f MB, allocated %.2f MB\n", 
		(float)texture_memory_used / megabyte, (float)texture_memory_allocated / megabyte);

	return VK_SUCCESS;
}

/* Which of the four texture samplers an image is read through, by type, flags
   and the pt_nearest / pt_bilerp_chars / pt_bilerp_pics settings. The answer is
   an index into the samplers in the order they are created above, which is also
   the order of D3D12_GLOBAL_SAMPLER_* - the D3D12 renderer (src/refresh/d3d12)
   calls this too, so both renderers sample every image the same way. It touches
   no Vulkan state and no cvars of its own: the caller passes the settings. */
int vkpt_image_sampler_kind(const image_t *q_img, int pt_nearest, int bilerp_chars, int bilerp_pics)
{
	if (q_img->type == IT_WALL || q_img->type == IT_SKIN) {
		/* pt_nearest - how world and model textures are sampled.

		     0  filtered (trilinear + anisotropic)
		     1  nearest magnification, linear mips + aniso - crisp texels
		        up close without the shimmer, on EVERY map
		     2  nearest, mip 0 only - crisp and noisy, on every map
		     3  as 1, but only on the COLOUR maps
		     4  as 2, but only on the colour maps

		   WHY 3 AND 4 EXIST. Modes 1 and 2 hit every texture a material
		   owns, and only one of them is a picture. Normal, roughness and
		   metallic maps are SHADING DATA sampled per hit, and point
		   sampling them quantises the surface itself: the normal map steps
		   between texels instead of sweeping, so a smooth wall lights in
		   flat facets and every specular highlight crawls between them as
		   the camera moves. That has nothing to do with wanting visible
		   texels, and under a temporal denoiser it is the difference that
		   shows up most.

		   So 3 and 4 point sample the albedo and the emissive - the two the
		   eye reads as "the texture" - and leave the data maps filtered.

		   IF_SRGB IS THE DISCRIMINATOR, and it is exact rather than a
		   guess: the material loader tags base and emissive IF_SRGB because
		   they are colour, and gives normal, roughness and metallic none
		   because they are not. The same split the renderer already needs
		   for correct decoding is the split wanted here. */
		const int  mode = pt_nearest;
		const bool colour_map = (q_img->flags & IF_SRGB) != 0;

		if (mode == 1 || (mode == 3 && colour_map))
			return VKPT_SAMPLER_NEAREST_MIPMAP_ANISO;
		else if (mode == 2 || (mode == 4 && colour_map))
			return VKPT_SAMPLER_NEAREST;
	} else if (q_img->flags & IF_NEAREST) {
		return VKPT_SAMPLER_NEAREST;
	} else if (q_img->flags & IF_BILERP) {
		return VKPT_SAMPLER_LINEAR_CLAMP;
	} else if (q_img->type == IT_SPRITE) {
		return VKPT_SAMPLER_LINEAR_CLAMP;
	} else if (q_img->type == IT_FONT) {
		return bilerp_chars == 0 ? VKPT_SAMPLER_NEAREST : VKPT_SAMPLER_LINEAR_CLAMP;
	} else if (q_img->type == IT_PIC) {
		return bilerp_pics == 0 ? VKPT_SAMPLER_NEAREST : VKPT_SAMPLER_LINEAR_CLAMP;
	}
	return VKPT_SAMPLER_DEFAULT;
}

/* Whether an image is on the GPU yet. One registered during a frame - a Doom 3
   effect's picture the first time it is drawn (client/doom3.c d3_fx_image:
   the machine gun's first flash, the first plasma ball's or rocket's blast) -
   gets its GPU image at the next frame's start (vkpt_textures_end_registration),
   and until then its descriptor is the invalid texture: a MAGENTA square (Matt,
   2026-11-28). Its users wait the frame out (transparency.c quad_drawable).

   ON D3D12 (vid_rtx 3) the GPU images are d3d12/textures.c's, and Vulkan's
   views stay null: this said "not yet" for every picture, so no Doom 3 effect
   quad was ever drawn there - Matt, 2026-11-30, on D3D12: the pipe's fire jet
   "just gone", "no muzzle flash on the pistol", "not seeing blood effects when
   I shoot the monsters" (the engine exported all of them: d3host -renderer at
   firejet1 and firing the pistol). The D3D12 renderer answers through
   vkpt_texture_on_gpu_hook (set in its R_Init, cleared in vkpt's). */
bool (*vkpt_texture_on_gpu_hook)(int index);

bool vkpt_texture_on_gpu(const image_t *image)
{
	if (!image)
		return false;
	const ptrdiff_t index = image - r_images;
	if (index < 0 || index >= MAX_RIMAGES)
		return false;
	if (vkpt_texture_on_gpu_hook)
		return vkpt_texture_on_gpu_hook((int)index);
	return tex_image_views[index] != VK_NULL_HANDLE;
}

// scratch for the batched descriptor write below; too large to sit on the stack
static VkDescriptorImageInfo descriptor_image_infos[MAX_RIMAGES];

void vkpt_textures_update_descriptor_set()
{
	if (!descriptor_set_dirty_flags[qvk.current_frame_index])
		return;

	descriptor_set_dirty_flags[qvk.current_frame_index] = 0;
	
	for(int i = 0; i < MAX_RIMAGES; i++) {
		image_t *q_img = r_images + i;
		
		VkImageView image_view = tex_image_views[i];
		if (image_view == VK_NULL_HANDLE)
			image_view = tex_invalid_texture_image_view;
		
		const VkSampler samplers[VKPT_NUM_SAMPLER_KINDS] = {
			[VKPT_SAMPLER_DEFAULT]               = qvk.tex_sampler,
			[VKPT_SAMPLER_NEAREST]               = qvk.tex_sampler_nearest,
			[VKPT_SAMPLER_NEAREST_MIPMAP_ANISO]  = qvk.tex_sampler_nearest_mipmap_aniso,
			[VKPT_SAMPLER_LINEAR_CLAMP]          = qvk.tex_sampler_linear_clamp,
		};
		VkSampler sampler = samplers[vkpt_image_sampler_kind(q_img, cvar_pt_nearest->integer,
			cvar_pt_bilerp_chars->integer, cvar_pt_bilerp_pics->integer)];

		VkDescriptorImageInfo *img_info = descriptor_image_infos + i;

		img_info->imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		img_info->imageView   = image_view;
		img_info->sampler     = sampler;
	}

	/* The whole binding is one descriptor array, so this is a single write of
	   MAX_RIMAGES elements rather than MAX_RIMAGES writes of one. It used to be the
	   latter, which costs 2048 driver calls every time the set is dirtied - barely
	   noticeable on a map load, but a cinematic dirties it on EVERY frame. */
	VkWriteDescriptorSet descriptor_set_write = {
		.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet          = qvk_get_current_desc_set_textures(),
		.dstBinding      = GLOBAL_TEXTURES_TEX_ARR_BINDING_IDX,
		.dstArrayElement = 0,
		.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		.descriptorCount = MAX_RIMAGES,
		.pImageInfo      = descriptor_image_infos,
	};

	vkUpdateDescriptorSets(qvk.device, 1, &descriptor_set_write, 0, NULL);
}

static VkResult
create_readback_image(VkImage *image, VkDeviceMemory *memory, VkDeviceSize *memory_size, VkFormat format, uint32_t width, uint32_t height)
{
	VkImageCreateInfo dump_image_info = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = format,
		.extent.width = width,
		.extent.height = height,
		.extent.depth = 1,
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.tiling = VK_IMAGE_TILING_LINEAR,
		.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};

	_VK(vkCreateImage(qvk.device, &dump_image_info, NULL, image));

	VkMemoryRequirements mem_req;
	vkGetImageMemoryRequirements(qvk.device, *image, &mem_req);

	VkMemoryAllocateInfo mem_alloc_info = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = mem_req.size,
		.memoryTypeIndex = get_memory_type(mem_req.memoryTypeBits,
									VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT),
	};

	_VK(vkAllocateMemory(qvk.device, &mem_alloc_info, NULL, memory));
	_VK(vkBindImageMemory(qvk.device, *image, *memory, 0));

	*memory_size = mem_req.size;

	return VK_SUCCESS;
}

static void
destroy_readback_image(VkImage *image, VkDeviceMemory *memory, VkDeviceSize *memory_size)
{
	vkDestroyImage(qvk.device, *image, NULL);
	*image = VK_NULL_HANDLE;

	vkFreeMemory(qvk.device, *memory, NULL);
	*memory = VK_NULL_HANDLE;
	*memory_size = 0;
}

static VkDeviceSize available_video_memory(void)
{
	VkDeviceSize mem = 0;
	for (uint32_t heap_num = 0; heap_num < qvk.mem_properties.memoryHeapCount; heap_num++)
	{
		if((qvk.mem_properties.memoryHeaps[heap_num].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0)
			mem += qvk.mem_properties.memoryHeaps[heap_num].size;
	}
	return mem;
}

/*
=================
vkpt_screen_image_profile

Which optional screen-image groups this configuration will actually use.  Built
only from cvars, never from per-frame state, because the images are rebuilt when
this value changes and a rebuild stalls for ~100 ms - photo mode, which is
entered by PAUSING, must not be able to trigger one mid-frame.  That is why the
accumulation group keys off pt_accumulation_rendering (the cvar that permits photo
mode) rather than is_accumulation_rendering_active() (whether it is running now).
=================
*/
extern cvar_t *cvar_flt_enable;
extern cvar_t *cvar_pt_accumulation_rendering;

uint32_t vkpt_screen_image_profile(void)
{
	uint32_t profile = 0;

	/* Mirrors evaluate_reference_mode(): enable_denoiser is flt_enable, forced false
	   when DLSS Ray Reconstruction is doing the denoising instead. */
	if (cvar_flt_enable && cvar_flt_enable->integer != 0 && !DLSSBypassDenoiser())
		profile |= SCREEN_IMG_GROUP_ASVGF_FILTER;

	if (cvar_pt_accumulation_rendering && cvar_pt_accumulation_rendering->integer > 0)
		profile |= SCREEN_IMG_GROUP_ACCUM;

	return profile;
}

/*
=================
image_is_active

False for an image nothing will write this session.  Being wrong here is a silent
renderer bug, so the rule used to pick these was mechanical: an image qualifies only
if EVERY shader that names it - as IMG_ or as TEX_ - belongs to a pass that is
skipped with the group.

Two traps that this list already accounts for:

 - The A/B pairs are swapped between bindings every frame by LIST_IMAGES_A_B /
   LIST_IMAGES_B_A, so a shader that only ever says _A still touches BOTH physical
   images on alternate frames.  A pair is therefore kept or dropped together.
 - ASVGF_RNG_SEED_A/B look like denoiser state and are read by the ray generation
   shaders every frame; ASVGF_COLOR is read by compositing.comp, and ASVGF_TAA_A/B by
   asvgf_taau.comp, all of which run whether or not the denoiser does.  None of the
   five is in this list.
=================
*/
static bool image_is_active(int index, uint32_t profile)
{
	switch (index)
	{
	case VKPT_IMG_ASVGF_HIST_COLOR_HF:
	case VKPT_IMG_ASVGF_ATROUS_PING_LF_SH:
	case VKPT_IMG_ASVGF_ATROUS_PONG_LF_SH:
	case VKPT_IMG_ASVGF_ATROUS_PING_LF_COCG:
	case VKPT_IMG_ASVGF_ATROUS_PONG_LF_COCG:
	case VKPT_IMG_ASVGF_ATROUS_PING_HF:
	case VKPT_IMG_ASVGF_ATROUS_PONG_HF:
	case VKPT_IMG_ASVGF_ATROUS_PING_SPEC:
	case VKPT_IMG_ASVGF_ATROUS_PONG_SPEC:
	case VKPT_IMG_ASVGF_ATROUS_PING_MOMENTS:
	case VKPT_IMG_ASVGF_ATROUS_PONG_MOMENTS:
	case VKPT_IMG_ASVGF_GRAD_LF_PING:
	case VKPT_IMG_ASVGF_GRAD_LF_PONG:
	case VKPT_IMG_ASVGF_GRAD_HF_SPEC_PING:
	case VKPT_IMG_ASVGF_GRAD_HF_SPEC_PONG:
	case VKPT_IMG_ASVGF_FILTERED_SPEC_A:
	case VKPT_IMG_ASVGF_FILTERED_SPEC_B:
	case VKPT_IMG_ASVGF_HIST_MOMENTS_HF_A:
	case VKPT_IMG_ASVGF_HIST_MOMENTS_HF_B:
	case VKPT_IMG_ASVGF_HIST_COLOR_LF_SH_A:
	case VKPT_IMG_ASVGF_HIST_COLOR_LF_SH_B:
	case VKPT_IMG_ASVGF_HIST_COLOR_LF_COCG_A:
	case VKPT_IMG_ASVGF_HIST_COLOR_LF_COCG_B:
	case VKPT_IMG_ASVGF_GRAD_SMPL_POS_A:
	case VKPT_IMG_ASVGF_GRAD_SMPL_POS_B:
		return (profile & SCREEN_IMG_GROUP_ASVGF_FILTER) != 0;

	/* Only asvgf_taau.comp's temporal_blend_factor > 0 branch, i.e. photo mode. */
	case VKPT_IMG_HQ_COLOR_INTERLEAVED:
		return (profile & SCREEN_IMG_GROUP_ACCUM) != 0;

	default:
		return true;
	}
}

/* image_is_active for the D3D12 renderer, whose G-buffer is the same list
   (d3d12/world.c ensure_images): an inactive image is made 1x1 there too. */
bool vkpt_screen_image_active(int index, uint32_t profile)
{
	return image_is_active(index, profile);
}

VkResult
vkpt_create_images()
{
	VkImageCreateInfo images_create_info[NUM_VKPT_IMAGES] = {
#define IMG_DO(_name, _binding, _vkformat, _glslformat, _w, _h) \
	[VKPT_IMG_##_name] = { \
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, \
		.imageType = VK_IMAGE_TYPE_2D, \
		.format = VK_FORMAT_##_vkformat, \
		.extent = { \
			.width  = _w, \
			.height = _h, \
			.depth  = 1 \
		}, \
		.mipLevels             = 1, \
		.arrayLayers           = 1, \
		.samples               = VK_SAMPLE_COUNT_1_BIT, \
		.tiling                = VK_IMAGE_TILING_OPTIMAL, \
		.usage                 = VK_IMAGE_USAGE_STORAGE_BIT \
		                       | VK_IMAGE_USAGE_TRANSFER_SRC_BIT \
		                       | VK_IMAGE_USAGE_TRANSFER_DST_BIT \
		                       | VK_IMAGE_USAGE_SAMPLED_BIT \
		                       | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, \
		.sharingMode           = VK_SHARING_MODE_EXCLUSIVE, \
		.queueFamilyIndexCount = qvk.queue_idx_graphics, \
		.initialLayout         = VK_IMAGE_LAYOUT_UNDEFINED, \
	},
LIST_IMAGES
LIST_IMAGES_A_B
#undef IMG_DO
	};

	// Written by primary rays on the graphics queue and read by the froxel
	// scatter pass, which runs on the compute queue under pt_async_compute.
	vkpt_image_sharing_graphics_compute(&images_create_info[VKPT_IMG_PT_PRIMARY_DIST]);

#ifdef VKPT_DEVICE_GROUPS
	if (qvk.device_count > 1)
	{
#define IMG_DO(_name, _binding, _vkformat, _glslformat, _w, _h) \
	images_create_info[VKPT_IMG_##_name].flags |= \
		VK_IMAGE_CREATE_SPLIT_INSTANCE_BIND_REGIONS_BIT;
LIST_IMAGES
LIST_IMAGES_A_B
#undef IMG_DO
	}
#endif

	size_t total_size = 0;
	size_t skipped_size = 0;
	int    skipped_count = 0;
	const uint32_t image_profile = vkpt_screen_image_profile();

	for(int i = 0; i < NUM_VKPT_IMAGES; i++)
	{
		if (!image_is_active(i, image_profile))
		{
			/* Create it once at full size purely to ask the driver what it would have
			   cost, so the log can report the saving rather than an estimate that does
			   not account for tiling padding.  Init-time only, and immediately freed. */
			VkImage probe;
			VkMemoryRequirements probe_req;
			_VK(vkCreateImage(qvk.device, images_create_info + i, NULL, &probe));
			vkGetImageMemoryRequirements(qvk.device, probe, &probe_req);
			vkDestroyImage(qvk.device, probe, NULL);
			skipped_size += align(probe_req.size, probe_req.alignment);
			skipped_count++;

			images_create_info[i].extent.width  = 1;
			images_create_info[i].extent.height = 1;
		}

		_VK(vkCreateImage(qvk.device, images_create_info + i, NULL, qvk.images + i));
		ATTACH_LABEL_VARIABLE(qvk.images[i], IMAGE);

		VkMemoryRequirements mem_req;
		vkGetImageMemoryRequirements(qvk.device, qvk.images[i], &mem_req);

		total_size += align(mem_req.size, mem_req.alignment);

		VkResult alloc_result = allocate_gpu_memory(mem_req, &mem_images[i]);
		if (alloc_result != VK_SUCCESS)
		{
            Com_Printf("Memory allocation error. Current total = %.2f MB, failed chunk = %.2f MB\n", (float)total_size / megabyte, (float)mem_req.size / megabyte);
            Com_Error(ERR_FATAL, "Failed to allocate GPU memory for screen-space textures!\n");
			return alloc_result;
		}

		ATTACH_LABEL_VARIABLE(mem_images[i], DEVICE_MEMORY);
		
		_VK(vkBindImageMemory(qvk.device, qvk.images[i], mem_images[i], 0));

#ifdef VKPT_DEVICE_GROUPS
		if (qvk.device_count > 1) {
			// create per-device local image bindings so we can copy back and forth

			// create copies of the same image object that will receive full per-GPU mappings
			for(int d = 0; d < qvk.device_count; d++)
			{
				_VK(vkCreateImage(qvk.device, images_create_info + i, NULL, &qvk.images_local[d][i]));
				ATTACH_LABEL_VARIABLE(qvk.images_local[d][i], IMAGE);

				uint32_t device_indices[VKPT_MAX_GPUS];

				for (int j = 0; j < VKPT_MAX_GPUS; j++)
				{
					// all GPUs attach to memory on one device for this image object
					device_indices[j] = (uint32_t)d;
				}

				// shut up lunarg
				{
					VkMemoryRequirements mem_req;
					vkGetImageMemoryRequirements(qvk.device, qvk.images_local[d][i], &mem_req);
				}

				VkBindImageMemoryDeviceGroupInfo device_group_info = {
					.sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_DEVICE_GROUP_INFO,
					.pNext = NULL,
					.deviceIndexCount = qvk.device_count,
					.pDeviceIndices = device_indices,
					.splitInstanceBindRegionCount = 0,
					.pSplitInstanceBindRegions = NULL,
				};

				VkBindImageMemoryInfo bind_info = {
					.sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO,
					.pNext = &device_group_info,
					.image = qvk.images_local[d][i],
					.memory = mem_images[i],
					.memoryOffset = 0,
				};

				_VK(vkBindImageMemory2(qvk.device, 1, &bind_info));
			}
		}
#endif
	}

	VkDeviceSize video_memory_size = available_video_memory();
	if(total_size > video_memory_size / 2)
	{
		Com_WPrintf("Warning: The renderer uses %.2f MB for internal screen-space resources, which is\n"
		            "more than half of the available video memory (%.2f MB). This may cause poor performance.\n"
		            "Consider limiting the maximum dynamic resolution scale, using a lower fixed resolution\n"
		            "scale, or lowering the output resolution.\n",
		            (float)total_size / megabyte, (float)video_memory_size / megabyte);
	}
	else
	{
		/* Always printed, not Com_DPrintf: that is compiled out in release, so the
		   only report of this figure was the over-half-of-VRAM warning above. That
		   left it invisible on exactly the machines where it is still large but not
		   yet alarming, and gave no way to measure a reduction in it. Console only,
		   though: entering and leaving photo mode rebuilds these images, and the
		   lines used to flash over the screen every time. */
		Con_SkipNotify(true);
		Com_Printf("Screen-space image memory: %.2f MB of %.2f MB video memory\n",
		           (float)total_size / megabyte, (float)video_memory_size / megabyte);
		Con_SkipNotify(false);
	}

	if (skipped_count > 0)
	{
		Con_SkipNotify(true);
		Com_Printf("Screen-space images: %d not allocated (%.2f MB saved) -%s%s\n",
		           skipped_count, (float)skipped_size / megabyte,
		           (image_profile & SCREEN_IMG_GROUP_ASVGF_FILTER) ? "" : " A-SVGF",
		           (image_profile & SCREEN_IMG_GROUP_ACCUM) ? "" : " photo-mode");
		Con_SkipNotify(false);
	}

	/* attach labels to images */
#define IMG_DO(_name, _binding, ...) \
	ATTACH_LABEL_VARIABLE_NAME(qvk.images[VKPT_IMG_##_name], IMAGE, #_name);
	LIST_IMAGES
	LIST_IMAGES_A_B
#undef IMG_DO


#define IMG_DO(_name, _binding, _vkformat, _glslformat, _w, _h) \
	[VKPT_IMG_##_name] = { \
		.sType      = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, \
		.viewType   = VK_IMAGE_VIEW_TYPE_2D, \
		.format     = VK_FORMAT_##_vkformat, \
		.image      = qvk.images[VKPT_IMG_##_name], \
		.subresourceRange = { \
			.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT, \
			.baseMipLevel   = 0, \
			.levelCount     = 1, \
			.baseArrayLayer = 0, \
			.layerCount     = 1 \
		}, \
		.components     = { \
			VK_COMPONENT_SWIZZLE_R, \
			VK_COMPONENT_SWIZZLE_G, \
			VK_COMPONENT_SWIZZLE_B, \
			VK_COMPONENT_SWIZZLE_A \
		}, \
	},

	VkImageViewCreateInfo images_view_create_info[NUM_VKPT_IMAGES] = {
		LIST_IMAGES
		LIST_IMAGES_A_B
	};
#undef IMG_DO


	for(int i = 0; i < NUM_VKPT_IMAGES; i++) {
		_VK(vkCreateImageView(qvk.device, images_view_create_info + i, NULL, qvk.images_views + i));

#ifdef VKPT_DEVICE_GROUPS
		if (qvk.device_count > 1) {
			for(int d = 0; d < qvk.device_count; d++) {
				VkImageViewCreateInfo info = images_view_create_info[i];
				info.image = qvk.images_local[d][i];
				_VK(vkCreateImageView(qvk.device, &info, NULL, &qvk.images_views_local[d][i]));
			}
		}
#endif
	}

	/* attach labels to image views */
#define IMG_DO(_name, ...) \
	ATTACH_LABEL_VARIABLE_NAME(qvk.images_views[VKPT_IMG_##_name], IMAGE_VIEW, #_name);
	LIST_IMAGES
	LIST_IMAGES_A_B
#undef IMG_DO

#define IMG_DO(_name, ...) \
	[VKPT_IMG_##_name] = { \
		.sampler     = VK_NULL_HANDLE, \
		.imageView   = qvk.images_views[VKPT_IMG_##_name], \
		.imageLayout = VK_IMAGE_LAYOUT_GENERAL \
	},
	VkDescriptorImageInfo desc_output_img_info[] = {
		LIST_IMAGES
		LIST_IMAGES_A_B
	};
#undef IMG_DO

	VkDescriptorImageInfo img_info[] = {
#define IMG_DO(_name, ...) \
		[VKPT_IMG_##_name] = { \
			.imageLayout = VK_IMAGE_LAYOUT_GENERAL, \
			.imageView   = qvk.images_views[VKPT_IMG_##_name], \
			.sampler     = qvk.tex_sampler_nearest, \
		},

		LIST_IMAGES
		LIST_IMAGES_A_B
	};
#undef IMG_DO

	for(int i = VKPT_IMG_BLOOM_HBLUR; i <= VKPT_IMG_BLOOM_VBLUR; i++) {
		img_info[i].sampler = qvk.tex_sampler_linear_clamp;
	}

	for (int i = VKPT_IMG_DLSS_BLOOM_HBLUR; i <= VKPT_IMG_DLSS_BLOOM_VBLUR; i++) {
		img_info[i].sampler = qvk.tex_sampler_linear_clamp;
	}

	img_info[VKPT_IMG_ASVGF_TAA_A].sampler = qvk.tex_sampler;
	img_info[VKPT_IMG_ASVGF_TAA_B].sampler = qvk.tex_sampler;
	img_info[VKPT_IMG_TAA_OUTPUT].sampler = qvk.tex_sampler;
	img_info[VKPT_IMG_DLSS_OUTPUT].sampler = qvk.tex_sampler;
	//img_info[VKPT_IMG_PT_DLSS_MOTION].sampler = qvk.tex_sampler;

	VkWriteDescriptorSet output_img_write[NUM_IMAGES * 2];

	for (int even_odd = 0; even_odd < 2; even_odd++)
	{
		/* create information to update descriptor sets */
#define IMG_DO(_name, _binding, ...) { \
			VkWriteDescriptorSet elem_image = { \
				.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, \
				.dstSet          = even_odd ? qvk.desc_set_textures_odd : qvk.desc_set_textures_even, \
				.dstBinding      = BINDING_OFFSET_IMAGES + _binding, \
				.dstArrayElement = 0, \
				.descriptorCount = 1, \
				.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, \
				.pImageInfo      = desc_output_img_info + VKPT_IMG_##_name, \
			}; \
			VkWriteDescriptorSet elem_texture = { \
				.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, \
				.dstSet          = even_odd ? qvk.desc_set_textures_odd : qvk.desc_set_textures_even, \
				.dstBinding      = BINDING_OFFSET_TEXTURES + _binding, \
				.dstArrayElement = 0, \
				.descriptorCount = 1, \
				.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, \
				.pImageInfo      = img_info + VKPT_IMG_##_name, \
			}; \
			output_img_write[VKPT_IMG_##_name] = elem_image; \
			output_img_write[VKPT_IMG_##_name + NUM_VKPT_IMAGES] = elem_texture; \
		}
		LIST_IMAGES;
		if (even_odd)
		{
			LIST_IMAGES_B_A;
		}
		else
		{
			LIST_IMAGES_A_B;
		}
#undef IMG_DO

		vkUpdateDescriptorSets(qvk.device, LENGTH(output_img_write), output_img_write, 0, NULL);
	}

	if (qvk.extent_unscaled.width * qvk.extent_unscaled.height > 0)
	{
		create_readback_image(&qvk.screenshot_image, &qvk.screenshot_image_memory, &qvk.screenshot_image_memory_size, qvk.surf_format.format, qvk.extent_unscaled.width, qvk.extent_unscaled.height);
    }
#ifdef VKPT_IMAGE_DUMPS
	create_readback_image(&qvk.dump_image, &qvk.dump_image_memory, &qvk.dump_image_memory_size, VK_FORMAT_R16G16B16A16_SFLOAT, qvk.extent_screen_images.width, qvk.extent_screen_images.height);
#endif

	VkCommandBuffer cmd_buf = vkpt_begin_command_buffer(&qvk.cmd_buffers_graphics);

	VkImageSubresourceRange subresource_range = {
		.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel   = 0,
		.levelCount     = 1,
		.baseArrayLayer = 0,
		.layerCount     = 1
	};

	for (int i = 0; i < NUM_VKPT_IMAGES; i++) {
		IMAGE_BARRIER(cmd_buf,
			.image = qvk.images[i],
			.subresourceRange = subresource_range,
			.srcAccessMask = 0,
			.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.newLayout = VK_IMAGE_LAYOUT_GENERAL,
		);

#ifdef VKPT_DEVICE_GROUPS
		if (qvk.device_count > 1) {
			for(int d = 0; d < qvk.device_count; d++) 
			{
				set_current_gpu(cmd_buf, d);

				IMAGE_BARRIER(cmd_buf,
					.image = qvk.images_local[d][i],
					.subresourceRange = subresource_range,
					.srcAccessMask = 0,
					.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
					.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
					.newLayout = VK_IMAGE_LAYOUT_GENERAL
				);
			}

			set_current_gpu(cmd_buf, ALL_GPUS);
		}
#endif

	}

	/* PT_LAYER_LIGHT_A/B (pt_dlss_guide_albedo_share 3) start empty. Only split
	   (glass, water) pixels are ever written, and a word is taken for history when
	   its frame stamp matches: whatever the memory held would, at a pixel nobody
	   writes, match one frame in 1024 for ever, and a neighbouring pane would mix
	   it into its own history. All zeroes reads as "no frames". (D3D12 creates its
	   screen images zeroed.) */
	{
		const VkClearColorValue empty = { .uint32 = { 0, 0, 0, 0 } };
		const VkImage layer_light[2] = {
			qvk.images[VKPT_IMG_PT_LAYER_LIGHT_A],
			qvk.images[VKPT_IMG_PT_LAYER_LIGHT_B],
		};
		for (int i = 0; i < 2; i++) {
			IMAGE_BARRIER(cmd_buf,
				.image = layer_light[i],
				.subresourceRange = subresource_range,
				.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
				.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
				.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
				.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);
			vkCmdClearColorImage(cmd_buf, layer_light[i], VK_IMAGE_LAYOUT_GENERAL, &empty, 1, &subresource_range);
			IMAGE_BARRIER(cmd_buf,
				.image = layer_light[i],
				.subresourceRange = subresource_range,
				.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
				.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
				.oldLayout = VK_IMAGE_LAYOUT_GENERAL,
				.newLayout = VK_IMAGE_LAYOUT_GENERAL,
			);
		}
	}

	/* dstAccessMask is 0, not HOST_READ. VK_ACCESS_HOST_READ_BIT is only valid
	   with VK_PIPELINE_STAGE_HOST_BIT, which ALL_COMMANDS (what IMAGE_BARRIER
	   uses) does NOT include, so validation rejects the pairing:

	     pImageMemoryBarriers[0].dstAccessMask (VK_ACCESS_2_HOST_READ_BIT) is
	     not supported by stage mask (VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT)

	   Nothing is lost by dropping it. This is the INITIAL transition of a
	   freshly created image out of VK_IMAGE_LAYOUT_UNDEFINED, which discards
	   contents by definition - there is no prior write for a destination access
	   mask to make visible. The screenshot's actual host read is ordered by the
	   fence it waits on after the copy, not by this. */
	IMAGE_BARRIER(cmd_buf,
		.image = qvk.screenshot_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = 0,
		.dstAccessMask = 0,
		.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL,
		);

#ifdef VKPT_IMAGE_DUMPS
	IMAGE_BARRIER(cmd_buf,
		.image = qvk.dump_image,
		.subresourceRange = subresource_range,
		.srcAccessMask = 0,
		.dstAccessMask = 0,   /* see the note on the screenshot image above */
		.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		.newLayout = VK_IMAGE_LAYOUT_GENERAL,
	);
#endif
	
	vkpt_submit_command_buffer_simple(cmd_buf, qvk.queue_graphics, true);

	vkpt_queue_wait_idle(qvk.queue_graphics);

	return VK_SUCCESS;
}

VkResult
vkpt_destroy_images()
{
	for(int i = 0; i < NUM_VKPT_IMAGES; i++) {
		vkDestroyImageView(qvk.device, qvk.images_views[i], NULL);
		vkDestroyImage    (qvk.device, qvk.images[i],       NULL);

		qvk.images_views[i] = VK_NULL_HANDLE;
		qvk.images[i]       = VK_NULL_HANDLE;

#ifdef VKPT_DEVICE_GROUPS
		if (qvk.device_count > 1) {
			for (int d = 0; d < qvk.device_count; d++)
			{
				vkDestroyImageView(qvk.device, qvk.images_views_local[d][i], NULL);
				vkDestroyImage(qvk.device, qvk.images_local[d][i], NULL);
				qvk.images_views_local[d][i] = VK_NULL_HANDLE;
				qvk.images_local[d][i] = VK_NULL_HANDLE;
			}
		}
#endif

		if (mem_images[i])
		{
			vkFreeMemory(qvk.device, mem_images[i], NULL);
			mem_images[i] = VK_NULL_HANDLE;
		}
	}

	destroy_readback_image(&qvk.screenshot_image, &qvk.screenshot_image_memory, &qvk.screenshot_image_memory_size);
#ifdef VKPT_IMAGE_DUMPS	
	destroy_readback_image(&qvk.dump_image, &qvk.dump_image_memory, &qvk.dump_image_memory_size);
#endif

	return VK_SUCCESS;
}

// vim: shiftwidth=4 noexpandtab tabstop=4 cindent
