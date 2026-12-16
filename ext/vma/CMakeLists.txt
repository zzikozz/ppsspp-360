# Vulkan Memory Allocator is only used by the Vulkan backend, which is disabled on
# Xbox 360 (vulkan4xenon has its own allocator). Build an empty interface target there.
if(XBOX360)
	add_library(vma INTERFACE)
else()
	add_library(vma STATIC
		vk_mem_alloc.cpp
		vk_mem_alloc.h
	)
endif()
