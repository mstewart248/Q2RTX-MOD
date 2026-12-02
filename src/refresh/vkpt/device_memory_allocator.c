/*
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

#include "shared/shared.h"

#include <vulkan/vulkan.h>
#include <assert.h>

#include "device_memory_allocator.h"
#include "buddy_allocator.h"

#include "vkpt.h"

// Block size optimized for placement of texture mip chains with up to 4 KB alignment
#define ALLOCATOR_BLOCK_SIZE (44 * 1024)

// Power-of-2 blocks, which is necessary for correct operation of the buddy allocator.
// The capacity is chosen to allow placement of up to 4096x4096 RGBA8 textures with mip chains.
#define ALLOCATOR_CAPACITY (ALLOCATOR_BLOCK_SIZE * 2048)

typedef struct SubAllocator
{
	VkDeviceMemory memory;
	BuddyAllocator* buddy_allocator;
	size_t memory_used;
	struct SubAllocator* next;
} SubAllocator;

typedef struct DeviceMemoryAllocator
{
	SubAllocator* sub_allocators[VK_MAX_MEMORY_TYPES];
    VkDevice device;
    size_t total_memory_allocated;
    size_t total_memory_used;
} DeviceMemoryAllocator;

int create_sub_allocator(DeviceMemoryAllocator* allocator, uint32_t memory_type, uint64_t alignment, uint64_t min_size);

DeviceMemoryAllocator* create_device_memory_allocator(VkDevice device)
{
	char* memory = Z_Mallocz(sizeof(DeviceMemoryAllocator));

	DeviceMemoryAllocator* allocator = (DeviceMemoryAllocator*)memory;
	allocator->device = device;

	return allocator;
}

/* A TEXTURE BIGGER THAN A BLOCK (2026-11-27). Every Quake 1 map with a
   teleporter died on Vulkan with "Failed to allocate GPU memory for game
   textures!": quake1.mat's textures/q1/#teleport takes Remix's 5120 x 6144
   water sprite sheet as its normal map, 160 MB with mips, and a block holds 88.
   The buddy allocator can never place that, so the old loop here made another
   88 MB block, failed in it too, and went on until vkAllocateMemory ran the
   card dry - the assert that would have said so is compiled out of Release.
   Now a request no block has room for gets one new block of its own size (still
   a power-of-2 multiple of the block size, which the buddy allocator needs), and
   if even that cannot take it, it fails once instead of eating the card. */
DMAResult allocate_device_memory(DeviceMemoryAllocator* allocator, DeviceMemory* device_memory)
{
	const uint32_t memory_type = device_memory->memory_type;
	SubAllocator* sub_allocator;

	for (sub_allocator = allocator->sub_allocators[memory_type]; sub_allocator; sub_allocator = sub_allocator->next)
	{
		if (buddy_allocator_allocate(sub_allocator->buddy_allocator, device_memory->size,
			device_memory->alignment, &device_memory->memory_offset) == BA_SUCCESS)
			break;
	}

	if (!sub_allocator)
	{
		if (!create_sub_allocator(allocator, memory_type, device_memory->alignment, device_memory->size))
		{
			device_memory->memory = VK_NULL_HANDLE;
			return DMA_NOT_ENOUGH_MEMORY;
		}

		sub_allocator = allocator->sub_allocators[memory_type];
		if (buddy_allocator_allocate(sub_allocator->buddy_allocator, device_memory->size,
			device_memory->alignment, &device_memory->memory_offset) != BA_SUCCESS)
		{
			device_memory->memory = VK_NULL_HANDLE;
			return DMA_NOT_ENOUGH_MEMORY;
		}
	}

	sub_allocator->memory_used += device_memory->size;
	device_memory->memory = sub_allocator->memory;

	//Com_DDPrintf("Allocated %.2f MB, total usage is %.2f in sub-allocator at 0x%p\n", 
	//	(float)device_memory->size / 1048576.f, (float)sub_allocator->memory_usage / 1048576.f , sub_allocator);
	allocator->total_memory_used += device_memory->size;

	return DMA_SUCCESS;
}

void free_device_memory(DeviceMemoryAllocator* allocator, const DeviceMemory* device_memory)
{
	SubAllocator* sub_allocator = allocator->sub_allocators[device_memory->memory_type];

	while (sub_allocator->memory != device_memory->memory)
		sub_allocator = sub_allocator->next;

	buddy_allocator_free(sub_allocator->buddy_allocator, device_memory->memory_offset, device_memory->size);

	sub_allocator->memory_used -= device_memory->size;
	allocator->total_memory_used -= device_memory->size;
}

void destroy_device_memory_allocator(DeviceMemoryAllocator* allocator)
{
	assert(allocator->total_memory_used == 0);

	for (uint32_t i = 0; i < VK_MAX_MEMORY_TYPES; i++)
	{
		SubAllocator* sub_allocator = allocator->sub_allocators[i];
		while (sub_allocator != NULL)
		{
			vkFreeMemory(allocator->device, sub_allocator->memory, NULL);
			SubAllocator* next = sub_allocator->next;
			Z_Free(sub_allocator);
			sub_allocator = next;
		}
	}

	Z_Free(allocator);
}

int create_sub_allocator(DeviceMemoryAllocator* allocator, uint32_t memory_type, uint64_t alignment, uint64_t min_size)
{
	uint64_t block_size = ALLOCATOR_BLOCK_SIZE;
	uint64_t capacity = ALLOCATOR_CAPACITY;

	// a block size the alignment does not divide could never place it
	if (alignment > block_size || (alignment && block_size % alignment))
	{
		block_size = alignment;
		capacity = 1;

		while (capacity < ALLOCATOR_CAPACITY)
			capacity *= 2;
	}

	// room for the request that made it (see allocate_device_memory)
	while (capacity < min_size)
		capacity *= 2;

	SubAllocator* sub_allocator = (SubAllocator*)Z_Mallocz(sizeof(SubAllocator));

	VkMemoryAllocateInfo memory_allocate_info = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = capacity,
		.memoryTypeIndex = memory_type
	};

#ifdef VKPT_DEVICE_GROUPS
	VkMemoryAllocateFlagsInfo mem_alloc_flags = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
		.flags = VK_MEMORY_ALLOCATE_DEVICE_MASK_BIT,
		.deviceMask = (1 << qvk.device_count) - 1
	};

	if (qvk.device_count > 1) {
		memory_allocate_info.pNext = &mem_alloc_flags;
	}
#endif

	const VkResult result = vkAllocateMemory(allocator->device, &memory_allocate_info, NULL, &sub_allocator->memory);
	if (result != VK_SUCCESS)
	{
		Z_Free(sub_allocator);
		return 0;
	}

	sub_allocator->buddy_allocator = create_buddy_allocator(capacity, block_size);
	sub_allocator->next = allocator->sub_allocators[memory_type];
	allocator->sub_allocators[memory_type] = sub_allocator;

	allocator->total_memory_allocated += capacity;

	return 1;
}

void get_device_malloc_stats(DeviceMemoryAllocator* allocator, size_t* memory_allocated, size_t* memory_used)
{
    if (memory_allocated) *memory_allocated = allocator->total_memory_allocated;
    if (memory_used) *memory_used = allocator->total_memory_used;
}
