#pragma once

#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_METAL_EXT 1
#define VK_USE_PLATFORM_MACOS_MVK 1
#include <vulkan/vulkan.h>

#include <cstdint>

struct DetroitMetalFXScaler;

// Surface <-> CAMetalLayer tracking
void detroit_metalfx_register_surface_layer(VkSurfaceKHR surface, const void* metal_layer);
void detroit_metalfx_register_surface_view(VkSurfaceKHR surface, const void* ns_view);
void detroit_metalfx_unregister_surface(VkSurfaceKHR surface);
bool detroit_metalfx_has_surface(VkSurfaceKHR surface);

// Queries current CAMetalLayer logical/physical extent.
bool detroit_metalfx_get_surface_extent(VkSurfaceKHR surface,
                                        bool retina_2x,
                                        uint32_t* out_w,
                                        uint32_t* out_h);

// Sets CAMetalLayer contentsScale & drawableSize before creating MoltenVK's real swapchain
// so MoltenVK creates a native 2x physical Retina swapchain.
void detroit_metalfx_prepare_layer_scale(VkSurfaceKHR surface,
                                         uint32_t target_w,
                                         uint32_t target_h);

// Create/destroy MTLFXSpatialScaler targeting an exported Vulkan MTLTexture (out_mtl_texture).
DetroitMetalFXScaler* detroit_metalfx_create_scaler(
    void* mtl_device,
    uint32_t render_w,
    uint32_t render_h,
    uint32_t out_w,
    uint32_t out_h,
    VkFormat vk_format,
    uint32_t image_count,
    void* const* src_mtl_textures,
    void* dst_mtl_texture);

void detroit_metalfx_destroy_scaler(DetroitMetalFXScaler* sc);

// Acquire next input slot (waits for previous MetalFX read of that slot to complete).
uint32_t detroit_metalfx_acquire_slot(DetroitMetalFXScaler* sc);

// Encode MTLFXSpatialScaler (src_textures[image_index] -> dst_mtl_texture) onto mtl_command_queue.
bool detroit_metalfx_encode_upscale(DetroitMetalFXScaler* sc,
                                    uint32_t image_index,
                                    void* mtl_command_queue);
