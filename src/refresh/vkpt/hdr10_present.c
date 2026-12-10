/*
Copyright (C) 2026 Matt Stewart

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

/* HDR10 OUTPUT FOR VULKAN (issue #33).

   Vulkan HDR used to need one surface format: R16G16B16A16_SFLOAT in the
   EXTENDED_SRGB_LINEAR (scRGB) colour space. A reporter's NVIDIA driver
   stopped offering it while Windows HDR was still on, and HDR turned itself
   off ("HDR was requested but no supported surface format was found"). D3D12
   kept working because DXGI takes scRGB on any HDR display. Drivers that drop
   scRGB still offer HDR10: a 10-bit format in the HDR10_ST2084 colour space.

   Everything in the renderer stays scRGB - the tone mapper, the HUD, film
   grain, the CRT, DLSS frame generation, DLSS 5, screenshots. Under HDR10 the
   swapchain the renderer sees is a set of FP16 images we own, one per real
   swapchain image (qvk.swap_chain_images and qvk.surf_format describe those).
   Just before the frame's submit, each image about to be presented is
   PQ-encoded into a scratch image (shader/hdr10_present.comp) and blitted into
   the real swapchain image. The blit converts FP16 to the 10-bit format and
   handles RGB/BGR order.

   vid_hdr_format picks the path: 0 scRGB when offered, otherwise HDR10
   (default); 1 scRGB only (the old behaviour); 2 HDR10 even when scRGB is
   offered. 2 is the A/B on a machine whose driver still offers scRGB: both
   paths should look the same. */

#include "vkpt.h"

static VkDescriptorSetLayout desc_set_layout;
static VkPipelineLayout      pipeline_layout;
static VkPipeline            pipeline;
static VkDescriptorPool      desc_pool;

typedef struct {
	VkImage        image;
	VkImageView    view;
	VkDeviceMemory memory;
} hdr10_image_t;

static struct {
	bool             active;
	uint32_t         count;
	VkExtent2D       extent;
	VkImage         *present_images;   // the swapchain's own, HDR10
	hdr10_image_t   *frames;           // what the renderer draws into, scRGB
	hdr10_image_t    scratch;          // the encoded frame on its way to the swapchain
	VkDescriptorSet *sets;             // per frame image: { frames[i], scratch }
} hdr10;

struct hdr10_push_constants {
	uint32_t width;
	uint32_t height;
};

#define HDR10_MAX_SETS 32

static void free_sets(void);

VkResult
vkpt_hdr10_initialize(void)
{
	VkDescriptorSetLayoutBinding bindings[] = {
		{
			.binding         = 0,
			.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
			.descriptorCount = 1,
			.stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT,
		},
		{
			.binding         = 1,
			.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
			.descriptorCount = 1,
			.stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT,
		},
	};

	VkDescriptorSetLayoutCreateInfo layout_info = {
		.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = LENGTH(bindings),
		.pBindings    = bindings,
	};
	_VK(vkCreateDescriptorSetLayout(qvk.device, &layout_info, NULL, &desc_set_layout));
	ATTACH_LABEL_VARIABLE(desc_set_layout, DESCRIPTOR_SET_LAYOUT);

	VkPushConstantRange push_constant_range = {
		.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
		.offset     = 0,
		.size       = sizeof(struct hdr10_push_constants)
	};

	CREATE_PIPELINE_LAYOUT(qvk.device, &pipeline_layout,
		.setLayoutCount         = 1,
		.pSetLayouts            = &desc_set_layout,
		.pushConstantRangeCount = 1,
		.pPushConstantRanges    = &push_constant_range
	);
	ATTACH_LABEL_VARIABLE(pipeline_layout, PIPELINE_LAYOUT);

	VkDescriptorPoolSize pool_size = {
		.type            = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
		.descriptorCount = HDR10_MAX_SETS * 2,
	};
	VkDescriptorPoolCreateInfo pool_info = {
		.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
		.maxSets       = HDR10_MAX_SETS,
		.poolSizeCount = 1,
		.pPoolSizes    = &pool_size,
	};
	_VK(vkCreateDescriptorPool(qvk.device, &pool_info, NULL, &desc_pool));
	ATTACH_LABEL_VARIABLE(desc_pool, DESCRIPTOR_POOL);

	return VK_SUCCESS;
}

VkResult
vkpt_hdr10_destroy(void)
{
	// the sets die with the pool; the next ensure_sets() makes new ones
	free_sets();
	vkDestroyDescriptorPool(qvk.device, desc_pool, NULL);
	desc_pool = VK_NULL_HANDLE;
	vkDestroyPipelineLayout(qvk.device, pipeline_layout, NULL);
	pipeline_layout = VK_NULL_HANDLE;
	vkDestroyDescriptorSetLayout(qvk.device, desc_set_layout, NULL);
	desc_set_layout = VK_NULL_HANDLE;

	return VK_SUCCESS;
}

VkResult
vkpt_hdr10_create_pipelines(void)
{
	VkComputePipelineCreateInfo pipeline_info = {
		.sType  = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
		.stage  = SHADER_STAGE(QVK_MOD_HDR10_PRESENT_COMP, VK_SHADER_STAGE_COMPUTE_BIT),
		.layout = pipeline_layout,
	};

	_VK(vkCreateComputePipelines(qvk.device, 0, 1, &pipeline_info, 0, &pipeline));
	ATTACH_LABEL_VARIABLE(pipeline, PIPELINE);

	return VK_SUCCESS;
}

VkResult
vkpt_hdr10_destroy_pipelines(void)
{
	vkDestroyPipeline(qvk.device, pipeline, NULL);
	pipeline = VK_NULL_HANDLE;

	return VK_SUCCESS;
}

/* The swapchain formats the HDR10 path can present to, best first. Each needs
   BLIT_DST, because the encoded frame reaches it through vkCmdBlitImage. */
bool
vkpt_hdr10_pick_format(const VkSurfaceFormatKHR avail[], uint32_t num, VkSurfaceFormatKHR *picked)
{
	static const VkFormat formats[] = {
		VK_FORMAT_A2B10G10R10_UNORM_PACK32,
		VK_FORMAT_A2R10G10B10_UNORM_PACK32,
		VK_FORMAT_R16G16B16A16_SFLOAT,
	};

	for (int i = 0; i < LENGTH(formats); i++) {
		for (uint32_t j = 0; j < num; j++) {
			if (avail[j].format != formats[i] || avail[j].colorSpace != VK_COLOR_SPACE_HDR10_ST2084_EXT)
				continue;

			VkFormatProperties props;
			vkGetPhysicalDeviceFormatProperties(qvk.physical_device, formats[i], &props);
			if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT))
				continue;

			*picked = avail[j];
			return true;
		}
	}
	return false;
}

static bool
create_image(hdr10_image_t *img, VkExtent2D extent, VkImageUsageFlags usage)
{
	VkImageCreateInfo image_info = {
		.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType     = VK_IMAGE_TYPE_2D,
		.format        = VK_FORMAT_R16G16B16A16_SFLOAT,
		.extent        = { extent.width, extent.height, 1 },
		.mipLevels     = 1,
		.arrayLayers   = 1,
		.samples       = VK_SAMPLE_COUNT_1_BIT,
		.tiling        = VK_IMAGE_TILING_OPTIMAL,
		.usage         = usage,
		.sharingMode   = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};

	// Through locals: a failed create leaves its output undefined, and
	// destroy_image must only see handles that exist.
	VkImage image;
	if (vkCreateImage(qvk.device, &image_info, NULL, &image) != VK_SUCCESS)
		return false;
	img->image = image;

	VkMemoryRequirements mem_req;
	vkGetImageMemoryRequirements(qvk.device, img->image, &mem_req);
	VkDeviceMemory memory;
	if (allocate_gpu_memory(mem_req, &memory) != VK_SUCCESS)
		return false;
	img->memory = memory;
	if (vkBindImageMemory(qvk.device, img->image, img->memory, 0) != VK_SUCCESS)
		return false;

	VkImageViewCreateInfo view_info = {
		.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.image    = img->image,
		.viewType = VK_IMAGE_VIEW_TYPE_2D,
		.format   = VK_FORMAT_R16G16B16A16_SFLOAT,
		.subresourceRange = {
			.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
			.baseMipLevel   = 0,
			.levelCount     = 1,
			.baseArrayLayer = 0,
			.layerCount     = 1
		},
	};
	VkImageView view;
	if (vkCreateImageView(qvk.device, &view_info, NULL, &view) != VK_SUCCESS)
		return false;
	img->view = view;
	return true;
}

static void
destroy_image(hdr10_image_t *img)
{
	if (img->view)
		vkDestroyImageView(qvk.device, img->view, NULL);
	if (img->image)
		vkDestroyImage(qvk.device, img->image, NULL);
	if (img->memory)
		vkFreeMemory(qvk.device, img->memory, NULL);
	memset(img, 0, sizeof(*img));
}

static void
free_sets(void)
{
	if (!hdr10.sets)
		return;
	for (uint32_t i = 0; i < hdr10.count; i++) {
		if (hdr10.sets[i] && desc_pool)
			vkFreeDescriptorSets(qvk.device, desc_pool, 1, &hdr10.sets[i]);
		hdr10.sets[i] = VK_NULL_HANDLE;
	}
}

/* The descriptor sets are made on first use, not with the images: at start-up
   the swapchain is created before vkpt_hdr10_initialize has run (R_Init_RTX). */
static bool
ensure_sets(void)
{
	if (!desc_pool || !hdr10.sets)
		return false;
	if (hdr10.sets[0])
		return true;

	for (uint32_t i = 0; i < hdr10.count; i++) {
		VkDescriptorSetAllocateInfo alloc_info = {
			.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
			.descriptorPool     = desc_pool,
			.descriptorSetCount = 1,
			.pSetLayouts        = &desc_set_layout,
		};
		VkDescriptorSet set;
		if (vkAllocateDescriptorSets(qvk.device, &alloc_info, &set) != VK_SUCCESS) {
			free_sets();
			return false;
		}
		hdr10.sets[i] = set;

		VkDescriptorImageInfo image_infos[] = {
			{ .imageView = hdr10.frames[i].view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL },
			{ .imageView = hdr10.scratch.view,   .imageLayout = VK_IMAGE_LAYOUT_GENERAL },
		};
		VkWriteDescriptorSet writes[] = {
			{
				.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet          = set,
				.dstBinding      = 0,
				.descriptorCount = 1,
				.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
				.pImageInfo      = &image_infos[0],
			},
			{
				.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet          = set,
				.dstBinding      = 1,
				.descriptorCount = 1,
				.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
				.pImageInfo      = &image_infos[1],
			},
		};
		vkUpdateDescriptorSets(qvk.device, LENGTH(writes), writes, 0, NULL);
	}
	return true;
}

void
vkpt_hdr10_swapchain_destroy(void)
{
	free_sets();
	free(hdr10.sets);
	if (hdr10.frames) {
		for (uint32_t i = 0; i < hdr10.count; i++)
			destroy_image(&hdr10.frames[i]);
		free(hdr10.frames);
	}
	destroy_image(&hdr10.scratch);
	free(hdr10.present_images);

	memset(&hdr10, 0, sizeof(hdr10));
}

bool
vkpt_hdr10_active(void)
{
	return hdr10.active;
}

/* Takes over `swapchain_images` (malloc'd, `count` long): they become the
   images that are presented. Returns a new malloc'd array of the FP16 images
   the renderer is to draw into instead, or NULL with nothing left behind. */
VkImage *
vkpt_hdr10_swapchain_create(VkImage *swapchain_images, uint32_t count, VkExtent2D extent)
{
	vkpt_hdr10_swapchain_destroy();

	if (count == 0 || count > HDR10_MAX_SETS) {
		Com_EPrintf("HDR10: %u swapchain images, %u at most\n", count, HDR10_MAX_SETS);
		return NULL;
	}

	VkImage *draw_images = malloc(count * sizeof(*draw_images));
	hdr10.frames = calloc(count, sizeof(*hdr10.frames));
	hdr10.sets   = calloc(count, sizeof(*hdr10.sets));
	hdr10.count  = count;
	hdr10.extent = extent;

	bool ok = draw_images && hdr10.frames && hdr10.sets;

	/* Everything the swapchain images were used for: the HUD's render pass,
	   blits and clears into them, screenshot copies out of them - and the
	   encode pass's read. */
	for (uint32_t i = 0; ok && i < count; i++) {
		ok = create_image(&hdr10.frames[i], extent,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT
			| VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
		if (ok)
			draw_images[i] = hdr10.frames[i].image;
	}

	if (ok)
		ok = create_image(&hdr10.scratch, extent,
			VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);

	if (!ok) {
		Com_EPrintf("HDR10: could not create the frame images\n");
		free(draw_images);
		vkpt_hdr10_swapchain_destroy();
		return NULL;
	}

	hdr10.present_images = swapchain_images;
	hdr10.active = true;
	return draw_images;
}

/* With the other swapchain images' first transition (create_swapchain): the
   real swapchain images to PRESENT_SRC_KHR, the scratch image to GENERAL, where
   it stays. The frame images are qvk.swap_chain_images and get the same
   transition as before. */
void
vkpt_hdr10_initial_layouts(VkCommandBuffer cmd)
{
	if (!hdr10.active)
		return;

	const VkImageSubresourceRange range = {
		.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel   = 0,
		.levelCount     = 1,
		.baseArrayLayer = 0,
		.layerCount     = 1
	};

	for (uint32_t i = 0; i < hdr10.count; i++) {
		IMAGE_BARRIER(cmd,
			.image            = hdr10.present_images[i],
			.subresourceRange = range,
			.srcAccessMask    = 0,
			.dstAccessMask    = 0,
			.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED,
			.newLayout        = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		);
	}

	IMAGE_BARRIER(cmd,
		.image            = hdr10.scratch.image,
		.subresourceRange = range,
		.srcAccessMask    = 0,
		.dstAccessMask    = VK_ACCESS_SHADER_WRITE_BIT,
		.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED,
		.newLayout        = VK_IMAGE_LAYOUT_GENERAL,
	);
}

/* Frame image `index` -> PQ -> swapchain image `index`. Called once per image
   presented this frame, after everything that draws into it (the HUD pass is
   the last). Leaves both in PRESENT_SRC_KHR, where the rest of the renderer
   expects a swapchain image to be. IMAGE_BARRIER waits on ALL_COMMANDS, which
   includes the COLOR_ATTACHMENT_OUTPUT stage the acquire semaphore is waited
   at, so the blit cannot run before the presentation engine let go of the
   image. */
void
vkpt_hdr10_encode(VkCommandBuffer cmd, uint32_t index)
{
	if (!hdr10.active || index >= hdr10.count)
		return;

	if (!pipeline || !ensure_sets()) {
		static bool warned = false;
		if (!warned) {
			warned = true;
			Com_EPrintf("HDR10: the encode pass is not ready, frames will be black\n");
		}
		return;
	}

	const VkImageSubresourceRange range = {
		.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
		.baseMipLevel   = 0,
		.levelCount     = 1,
		.baseArrayLayer = 0,
		.layerCount     = 1
	};
	VkImage frame   = hdr10.frames[index].image;
	VkImage scratch = hdr10.scratch.image;
	VkImage present = hdr10.present_images[index];

	// the frame: last written by the HUD pass, a blit or a clear
	IMAGE_BARRIER(cmd,
		.image            = frame,
		.subresourceRange = range,
		.srcAccessMask    = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask    = VK_ACCESS_SHADER_READ_BIT,
		.oldLayout        = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout        = VK_IMAGE_LAYOUT_GENERAL,
	);
	// the scratch image: the previous image's blit read it
	IMAGE_BARRIER(cmd,
		.image            = scratch,
		.subresourceRange = range,
		.srcAccessMask    = VK_ACCESS_TRANSFER_READ_BIT,
		.dstAccessMask    = VK_ACCESS_SHADER_WRITE_BIT,
		.oldLayout        = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout        = VK_IMAGE_LAYOUT_GENERAL,
	);

	struct hdr10_push_constants push = {
		.width  = hdr10.extent.width,
		.height = hdr10.extent.height,
	};
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
		pipeline_layout, 0, 1, &hdr10.sets[index], 0, NULL);
	vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
		0, sizeof(push), &push);
	vkCmdDispatch(cmd, (push.width + 15) / 16, (push.height + 15) / 16, 1);

	IMAGE_BARRIER(cmd,
		.image            = scratch,
		.subresourceRange = range,
		.srcAccessMask    = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask    = VK_ACCESS_TRANSFER_READ_BIT,
		.oldLayout        = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout        = VK_IMAGE_LAYOUT_GENERAL,
	);
	IMAGE_BARRIER(cmd,
		.image            = present,
		.subresourceRange = range,
		.srcAccessMask    = 0,
		.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout        = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
	);

	VkOffset3D size = { (int32_t)hdr10.extent.width, (int32_t)hdr10.extent.height, 1 };
	VkImageBlit blit = {
		.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.srcOffsets     = { [1] = size },
		.dstOffsets     = { [1] = size },
	};
	vkCmdBlitImage(cmd,
		scratch, VK_IMAGE_LAYOUT_GENERAL,
		present, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		1, &blit, VK_FILTER_NEAREST);

	IMAGE_BARRIER(cmd,
		.image            = present,
		.subresourceRange = range,
		.srcAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask    = 0,
		.oldLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		.newLayout        = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
	);
	// back where the next frame's writes (and a screenshot's copy) expect it
	IMAGE_BARRIER(cmd,
		.image            = frame,
		.subresourceRange = range,
		.srcAccessMask    = VK_ACCESS_SHADER_READ_BIT,
		.dstAccessMask    = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT
		                  | VK_ACCESS_TRANSFER_WRITE_BIT,
		.oldLayout        = VK_IMAGE_LAYOUT_GENERAL,
		.newLayout        = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
	);
}
