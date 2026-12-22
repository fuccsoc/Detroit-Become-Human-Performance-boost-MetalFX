#import "detroit_metalfx.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace {

std::mutex g_surface_mutex;
std::unordered_map<VkSurfaceKHR, CAMetalLayer*> g_surface_layers;

bool metalfx_debug_enabled() {
    static const bool enabled = []() {
        const char* v = std::getenv("DETROIT_METALFX_DEBUG");
        return v && std::strcmp(v, "1") == 0;
    }();
    return enabled;
}

}  // namespace

struct DetroitMetalFXScaler {
    id<MTLDevice> device = nil;
    id<MTLFXSpatialScaler> scaler = nil;
    id<MTLTexture> dst_texture = nil;
    id<MTLTexture> mfx_private_dst = nil;  // Used when dst_texture is Shared or in direct CAMetalLayer mode
    CAMetalLayer* direct_layer = nil;      // Non-nil for direct async CAMetalLayer present (KosmicKrisp)
    dispatch_queue_t present_queue = nil;
    uint32_t render_w = 0;
    uint32_t render_h = 0;
    uint32_t out_w = 0;
    uint32_t out_h = 0;
    uint32_t image_count = 0;
    uint32_t next_slot = 0;
    uint32_t error_log_count = 0;
    bool logged_first = false;
    std::vector<id<MTLTexture>> slot_textures;
    std::vector<dispatch_semaphore_t> slot_sems;
};

void detroit_metalfx_register_surface_layer(VkSurfaceKHR surface, const void* metal_layer) {
    if (surface == VK_NULL_HANDLE || !metal_layer) return;
    @autoreleasepool {
        CAMetalLayer* layer = (__bridge CAMetalLayer*)metal_layer;
        if (![layer isKindOfClass:[CAMetalLayer class]]) return;
        std::lock_guard<std::mutex> lk(g_surface_mutex);
        auto it = g_surface_layers.find(surface);
        if (it != g_surface_layers.end() && it->second) {
            CFRelease((__bridge CFTypeRef)it->second);
        }
        CFRetain((__bridge CFTypeRef)layer);
        g_surface_layers[surface] = layer;
        if (metalfx_debug_enabled()) {
            std::fprintf(stderr,
                         "[detroit-metalfx] Registered surface=%p -> CAMetalLayer=%p (bounds=%.0fx%.0f scale=%.1f)\n",
                         (void*)surface, (__bridge void*)layer,
                         layer.bounds.size.width, layer.bounds.size.height, layer.contentsScale);
        }
    }
}

void detroit_metalfx_register_surface_view(VkSurfaceKHR surface, const void* ns_view) {
    if (surface == VK_NULL_HANDLE || !ns_view) return;
    @autoreleasepool {
        id obj = (__bridge id)ns_view;
        if ([obj isKindOfClass:[CAMetalLayer class]]) {
            detroit_metalfx_register_surface_layer(surface, ns_view);
            return;
        }
        if ([obj isKindOfClass:[NSView class]]) {
            NSView* view = (NSView*)obj;
            CALayer* l = view.layer;
            if (l && [l isKindOfClass:[CAMetalLayer class]]) {
                detroit_metalfx_register_surface_layer(surface, (__bridge const void*)l);
                return;
            }
            if (l) {
                for (CALayer* sub in [l.sublayers reverseObjectEnumerator]) {
                    if ([sub isKindOfClass:[CAMetalLayer class]]) {
                        detroit_metalfx_register_surface_layer(surface, (__bridge const void*)sub);
                        return;
                    }
                }
            }
        }
    }
}

void detroit_metalfx_unregister_surface(VkSurfaceKHR surface) {
    if (surface == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lk(g_surface_mutex);
    auto it = g_surface_layers.find(surface);
    if (it != g_surface_layers.end()) {
        if (it->second) CFRelease((__bridge CFTypeRef)it->second);
        g_surface_layers.erase(it);
    }
}

bool detroit_metalfx_has_surface(VkSurfaceKHR surface) {
    std::lock_guard<std::mutex> lk(g_surface_mutex);
    return g_surface_layers.find(surface) != g_surface_layers.end();
}

bool detroit_metalfx_get_surface_extent(VkSurfaceKHR surface,
                                        bool retina_2x,
                                        uint32_t* out_w,
                                        uint32_t* out_h) {
    CAMetalLayer* layer = nil;
    {
        std::lock_guard<std::mutex> lk(g_surface_mutex);
        auto it = g_surface_layers.find(surface);
        if (it == g_surface_layers.end() || !it->second) return false;
        layer = it->second;
    }
    @autoreleasepool {
        CGSize sz = layer.bounds.size;
        CGFloat scale = retina_2x ? std::max<CGFloat>(layer.contentsScale, 2.0) : std::max<CGFloat>(layer.contentsScale, 1.0);
        if (sz.width <= 0 || sz.height <= 0) {
            sz = layer.drawableSize;
            scale = 1.0;
        }
        uint32_t w = static_cast<uint32_t>(std::lround(sz.width * scale));
        uint32_t h = static_cast<uint32_t>(std::lround(sz.height * scale));
        if (w < 64 || h < 64) return false;
        if (out_w) *out_w = w;
        if (out_h) *out_h = h;
        return true;
    }
}

bool detroit_metalfx_get_logical_bounds(VkSurfaceKHR surface,
                                        uint32_t* out_w,
                                        uint32_t* out_h) {
    CAMetalLayer* layer = nil;
    {
        std::lock_guard<std::mutex> lk(g_surface_mutex);
        auto it = g_surface_layers.find(surface);
        if (it == g_surface_layers.end() || !it->second) return false;
        layer = it->second;
    }
    @autoreleasepool {
        CGSize sz = layer.bounds.size;
        uint32_t w = static_cast<uint32_t>(std::lround(sz.width));
        uint32_t h = static_cast<uint32_t>(std::lround(sz.height));
        if (w < 64 || h < 64) return false;
        if (out_w) *out_w = w;
        if (out_h) *out_h = h;
        return true;
    }
}

void* detroit_metalfx_create_default_device() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        return dev ? (__bridge_retained void*)dev : nullptr;
    }
}

void* detroit_metalfx_create_command_queue(void* mtl_device) {
    if (!mtl_device) return nullptr;
    @autoreleasepool {
        id<MTLDevice> dev = (__bridge id<MTLDevice>)mtl_device;
        id<MTLCommandQueue> q = [dev newCommandQueue];
        return q ? (__bridge_retained void*)q : nullptr;
    }
}

void* detroit_metalfx_texture_from_heap(void* mtl_heap,
                                        uint32_t w,
                                        uint32_t h,
                                        VkFormat vk_format) {
    if (!mtl_heap || w == 0 || h == 0) return nullptr;
    @autoreleasepool {
        id<MTLHeap> heap = (__bridge id<MTLHeap>)mtl_heap;
        MTLPixelFormat fmt = (vk_format == VK_FORMAT_B8G8R8A8_SRGB)
                                 ? MTLPixelFormatBGRA8Unorm_sRGB
                                 : MTLPixelFormatBGRA8Unorm;
        MTLTextureDescriptor* td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:w height:h mipmapped:NO];
        td.storageMode = heap.storageMode;
        td.hazardTrackingMode = heap.hazardTrackingMode;
        td.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget | MTLTextureUsagePixelFormatView;
        id<MTLTexture> tex = [heap newTextureWithDescriptor:td offset:0];
        return tex ? (__bridge_retained void*)tex : nullptr;
    }
}

void detroit_metalfx_release_obj(void* obj) {
    if (obj) CFRelease(obj);
}

void detroit_metalfx_prepare_layer_scale(VkSurfaceKHR surface,
                                         uint32_t target_w,
                                         uint32_t target_h) {
    CAMetalLayer* layer = nil;
    {
        std::lock_guard<std::mutex> lk(g_surface_mutex);
        auto it = g_surface_layers.find(surface);
        if (it == g_surface_layers.end() || !it->second) return;
        layer = it->second;
    }
    @autoreleasepool {
        void (^apply)(void) = ^{
            @autoreleasepool {
                [CATransaction begin];
                [CATransaction setDisableActions:YES];
                CGFloat bw = layer.bounds.size.width;
                if (bw > 0.0) {
                    CGFloat target_scale = std::max<CGFloat>(1.0, static_cast<CGFloat>(target_w) / bw);
                    layer.contentsScale = target_scale;
                }
                layer.drawableSize = CGSizeMake(static_cast<CGFloat>(target_w), static_cast<CGFloat>(target_h));
                [CATransaction commit];
                [CATransaction flush];
            }
        };
        apply();
        if (![NSThread isMainThread]) {
            dispatch_async(dispatch_get_main_queue(), apply);
        }
    }
}

DetroitMetalFXScaler* detroit_metalfx_create_scaler(
    void* mtl_device,
    uint32_t render_w,
    uint32_t render_h,
    uint32_t out_w,
    uint32_t out_h,
    VkFormat vk_format,
    uint32_t image_count,
    void* const* src_mtl_textures,
    void* dst_mtl_texture) {
    if (!mtl_device || !src_mtl_textures || !dst_mtl_texture || image_count == 0) return nullptr;

    @autoreleasepool {
        id<MTLDevice> dev = (__bridge id<MTLDevice>)mtl_device;
        if (![MTLFXSpatialScalerDescriptor supportsDevice:dev]) {
            std::fprintf(stderr, "[detroit-metalfx] Device does not support MTLFXSpatialScaler\n");
            return nullptr;
        }

        MTLPixelFormat in_fmt = (vk_format == VK_FORMAT_B8G8R8A8_SRGB)
                                    ? MTLPixelFormatBGRA8Unorm_sRGB
                                    : MTLPixelFormatBGRA8Unorm;
        MTLPixelFormat out_fmt = in_fmt;

        MTLFXSpatialScalerDescriptor* desc = [[MTLFXSpatialScalerDescriptor alloc] init];
        desc.inputWidth = render_w;
        desc.inputHeight = render_h;
        desc.outputWidth = out_w;
        desc.outputHeight = out_h;
        desc.colorTextureFormat = in_fmt;
        desc.outputTextureFormat = out_fmt;
        desc.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;

        id<MTLFXSpatialScaler> scaler = [desc newSpatialScalerWithDevice:dev];
        if (!scaler && in_fmt != MTLPixelFormatBGRA8Unorm) {
            desc.colorTextureFormat = MTLPixelFormatBGRA8Unorm;
            desc.outputTextureFormat = MTLPixelFormatBGRA8Unorm;
            scaler = [desc newSpatialScalerWithDevice:dev];
        }
        if (!scaler) {
            std::fprintf(stderr,
                         "[detroit-metalfx] Failed to create MTLFXSpatialScaler (%ux%u -> %ux%u fmt=%u)\n",
                         render_w, render_h, out_w, out_h, static_cast<unsigned>(in_fmt));
            return nullptr;
        }

        id<MTLTexture> dst = (__bridge id<MTLTexture>)dst_mtl_texture;
        if (dst.pixelFormat != scaler.outputTextureFormat) {
            id<MTLTexture> view = [dst newTextureViewWithPixelFormat:scaler.outputTextureFormat];
            if (view) dst = view;
        }
        id<MTLTexture> private_dst = nil;
        if ((dst.usage & scaler.outputTextureUsage) != scaler.outputTextureUsage ||
            dst.storageMode != MTLStorageModePrivate) {
            // Allocate Private intermediate target for MetalFX and GPU-blit into dst (e.g. KosmicKrisp Shared MTLHeap)
            MTLTextureDescriptor* ptd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:scaler.outputTextureFormat
                                                                                           width:out_w
                                                                                          height:out_h
                                                                                       mipmapped:NO];
            ptd.storageMode = MTLStorageModePrivate;
            ptd.usage = scaler.outputTextureUsage | MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
            private_dst = [dev newTextureWithDescriptor:ptd];
            if (!private_dst) {
                std::fprintf(stderr,
                             "[detroit-metalfx] Failed to allocate Private intermediate dst (%ux%u)\n",
                             out_w, out_h);
                return nullptr;
            }
        }

        auto* sc = new DetroitMetalFXScaler();
        sc->device = dev;
        sc->scaler = scaler;
        sc->dst_texture = dst;
        sc->mfx_private_dst = private_dst;
        sc->render_w = render_w;
        sc->render_h = render_h;
        sc->out_w = out_w;
        sc->out_h = out_h;
        sc->image_count = image_count;
        sc->slot_textures.reserve(image_count);
        sc->slot_sems.reserve(image_count);
        for (uint32_t i = 0; i < image_count; ++i) {
            id<MTLTexture> tex = (__bridge id<MTLTexture>)src_mtl_textures[i];
            if (tex && tex.pixelFormat != scaler.colorTextureFormat) {
                id<MTLTexture> view = [tex newTextureViewWithPixelFormat:scaler.colorTextureFormat];
                if (view) tex = view;
            }
            sc->slot_textures.push_back(tex);
            sc->slot_sems.push_back(dispatch_semaphore_create(1));
        }

        std::fprintf(stderr,
                     "[detroit-metalfx] Created MTLFXSpatialScaler: %ux%u -> %ux%u "
                     "(slots=%u fmt=%u mode=Perceptual dstStorage=%lu dstUsage=0x%lx)\n",
                     render_w, render_h, out_w, out_h, image_count,
                     static_cast<unsigned>(scaler.colorTextureFormat),
                     static_cast<unsigned long>(dst.storageMode),
                     static_cast<unsigned long>(dst.usage));
        return sc;
    }
}

DetroitMetalFXScaler* detroit_metalfx_create_direct_scaler(
    void* mtl_device,
    VkSurfaceKHR surface,
    uint32_t render_w,
    uint32_t render_h,
    uint32_t out_w,
    uint32_t out_h,
    VkFormat vk_format,
    VkPresentModeKHR present_mode,
    uint32_t image_count,
    void* const* src_mtl_textures) {
    if (!mtl_device || !src_mtl_textures || image_count == 0) return nullptr;

    CAMetalLayer* layer = nil;
    {
        std::lock_guard<std::mutex> lk(g_surface_mutex);
        auto it = g_surface_layers.find(surface);
        if (it == g_surface_layers.end() || !it->second) return nullptr;
        layer = it->second;
    }

    @autoreleasepool {
        id<MTLDevice> dev = (__bridge id<MTLDevice>)mtl_device;
        if (![MTLFXSpatialScalerDescriptor supportsDevice:dev]) {
            std::fprintf(stderr, "[detroit-metalfx] Device does not support MTLFXSpatialScaler\n");
            return nullptr;
        }

        MTLPixelFormat in_fmt = (vk_format == VK_FORMAT_B8G8R8A8_SRGB)
                                    ? MTLPixelFormatBGRA8Unorm_sRGB
                                    : MTLPixelFormatBGRA8Unorm;
        MTLPixelFormat out_fmt = in_fmt;

        MTLFXSpatialScalerDescriptor* desc = [[MTLFXSpatialScalerDescriptor alloc] init];
        desc.inputWidth = render_w;
        desc.inputHeight = render_h;
        desc.outputWidth = out_w;
        desc.outputHeight = out_h;
        desc.colorTextureFormat = in_fmt;
        desc.outputTextureFormat = out_fmt;
        desc.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;

        id<MTLFXSpatialScaler> scaler = [desc newSpatialScalerWithDevice:dev];
        if (!scaler && in_fmt != MTLPixelFormatBGRA8Unorm) {
            desc.colorTextureFormat = MTLPixelFormatBGRA8Unorm;
            desc.outputTextureFormat = MTLPixelFormatBGRA8Unorm;
            scaler = [desc newSpatialScalerWithDevice:dev];
        }
        if (!scaler) {
            std::fprintf(stderr,
                         "[detroit-metalfx] Failed to create direct MTLFXSpatialScaler (%ux%u -> %ux%u)\n",
                         render_w, render_h, out_w, out_h);
            return nullptr;
        }

        MTLTextureDescriptor* ptd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:scaler.outputTextureFormat
                                                                                       width:out_w
                                                                                      height:out_h
                                                                                   mipmapped:NO];
        ptd.storageMode = MTLStorageModePrivate;
        ptd.usage = scaler.outputTextureUsage | MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        id<MTLTexture> private_dst = [dev newTextureWithDescriptor:ptd];
        if (!private_dst) return nullptr;

        BOOL vsync = (present_mode == VK_PRESENT_MODE_FIFO_KHR || present_mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR);
        MTLPixelFormat layer_fmt = (vk_format == VK_FORMAT_B8G8R8A8_SRGB)
                                       ? MTLPixelFormatBGRA8Unorm_sRGB
                                       : MTLPixelFormatBGRA8Unorm;
        void (^configure_layer)(void) = ^{
            @autoreleasepool {
                [CATransaction begin];
                [CATransaction setDisableActions:YES];
                layer.device = dev;
                layer.pixelFormat = layer_fmt;
                layer.framebufferOnly = YES;
                layer.maximumDrawableCount = 3;
                layer.displaySyncEnabled = vsync;
                CGFloat bw = layer.bounds.size.width;
                if (bw > 0.0) {
                    layer.contentsScale = std::max<CGFloat>(1.0, static_cast<CGFloat>(out_w) / bw);
                }
                layer.drawableSize = CGSizeMake(static_cast<CGFloat>(out_w), static_cast<CGFloat>(out_h));
                [CATransaction commit];
                [CATransaction flush];
            }
        };
        configure_layer();
        if (![NSThread isMainThread]) {
            dispatch_async(dispatch_get_main_queue(), configure_layer);
        }

        auto* sc = new DetroitMetalFXScaler();
        sc->device = dev;
        sc->scaler = scaler;
        sc->mfx_private_dst = private_dst;
        sc->direct_layer = layer;
        sc->present_queue = dispatch_queue_create("com.detroitmac.metalfx.present", DISPATCH_QUEUE_SERIAL);
        sc->render_w = render_w;
        sc->render_h = render_h;
        sc->out_w = out_w;
        sc->out_h = out_h;
        sc->image_count = image_count;
        sc->slot_textures.reserve(image_count);
        sc->slot_sems.reserve(image_count);
        for (uint32_t i = 0; i < image_count; ++i) {
            id<MTLTexture> tex = (__bridge id<MTLTexture>)src_mtl_textures[i];
            if (tex && tex.pixelFormat != scaler.colorTextureFormat) {
                id<MTLTexture> view = [tex newTextureViewWithPixelFormat:scaler.colorTextureFormat];
                if (view) tex = view;
            }
            sc->slot_textures.push_back(tex);
            sc->slot_sems.push_back(dispatch_semaphore_create(1));
        }

        std::fprintf(stderr,
                     "[detroit-metalfx] Created DIRECT ASYNC MTLFXSpatialScaler: %ux%u -> %ux%u "
                     "(slots=%u fmt=%u vsync=%d layer=%p)\n",
                     render_w, render_h, out_w, out_h, image_count,
                     static_cast<unsigned>(scaler.colorTextureFormat),
                     vsync ? 1 : 0, (__bridge void*)layer);
        return sc;
    }
}

void detroit_metalfx_destroy_scaler(DetroitMetalFXScaler* sc) {
    if (!sc) return;
    @autoreleasepool {
        if (sc->present_queue) {
            // Drain all in-flight async present blocks before freeing resources
            dispatch_sync(sc->present_queue, ^{});
        }
        for (uint32_t i = 0; i < sc->slot_sems.size(); ++i) {
            dispatch_semaphore_wait(sc->slot_sems[i],
                                    dispatch_time(DISPATCH_TIME_NOW, 1000LL * 1000LL * 1000LL));
            dispatch_semaphore_signal(sc->slot_sems[i]);
        }
        sc->slot_textures.clear();
        sc->slot_sems.clear();
        sc->present_queue = nil;
        sc->direct_layer = nil;
        sc->mfx_private_dst = nil;
        sc->dst_texture = nil;
        sc->scaler = nil;
        sc->device = nil;
        delete sc;
    }
}

uint32_t detroit_metalfx_acquire_slot(DetroitMetalFXScaler* sc) {
    if (!sc || sc->image_count == 0) return 0;
    uint32_t idx = (sc->next_slot++) % sc->image_count;
    dispatch_semaphore_wait(sc->slot_sems[idx],
                            dispatch_time(DISPATCH_TIME_NOW, 2000LL * 1000LL * 1000LL));
    return idx;
}

bool detroit_metalfx_encode_upscale(DetroitMetalFXScaler* sc,
                                    uint32_t image_index,
                                    void* mtl_command_queue,
                                    bool wait_completed) {
    if (!sc || image_index >= sc->image_count || !mtl_command_queue) return false;

    @autoreleasepool {
        dispatch_semaphore_t sem = sc->slot_sems[image_index];
        id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)mtl_command_queue;
        id<MTLTexture> src = sc->slot_textures[image_index];
        if (!queue || !src || !sc->scaler || !sc->dst_texture) {
            dispatch_semaphore_signal(sem);
            return false;
        }

        id<MTLCommandBuffer> cmdBuf = [queue commandBuffer];
        if (!cmdBuf) {
            dispatch_semaphore_signal(sem);
            return false;
        }
        cmdBuf.label = @"DetroitMetalFXSpatialUpscale";

        id<MTLTexture> scaler_out = sc->mfx_private_dst ? sc->mfx_private_dst : sc->dst_texture;
        sc->scaler.colorTexture = src;
        sc->scaler.inputContentWidth = sc->render_w;
        sc->scaler.inputContentHeight = sc->render_h;
        sc->scaler.outputTexture = scaler_out;
        [sc->scaler encodeToCommandBuffer:cmdBuf];

        if (sc->mfx_private_dst) {
            id<MTLBlitCommandEncoder> blit = [cmdBuf blitCommandEncoder];
            if (blit) {
                [blit copyFromTexture:sc->mfx_private_dst
                          sourceSlice:0
                          sourceLevel:0
                         sourceOrigin:MTLOriginMake(0, 0, 0)
                           sourceSize:MTLSizeMake(sc->out_w, sc->out_h, 1)
                            toTexture:sc->dst_texture
                     destinationSlice:0
                     destinationLevel:0
                    destinationOrigin:MTLOriginMake(0, 0, 0)];
                [blit endEncoding];
            }
        }

        if (!sc->logged_first) {
            sc->logged_first = true;
            std::fprintf(stderr,
                         "[detroit-metalfx] Upscale active: %lux%lu -> %lux%lu (%s)\n",
                         static_cast<unsigned long>(src.width),
                         static_cast<unsigned long>(src.height),
                         static_cast<unsigned long>(sc->dst_texture.width),
                         static_cast<unsigned long>(sc->dst_texture.height),
                         sc->mfx_private_dst ? "KosmicKrisp MTLHeap + MetalFX" : "real MoltenVK present");
        }

        [cmdBuf addCompletedHandler:^(id<MTLCommandBuffer> _Nonnull cb) {
            if (cb.status != MTLCommandBufferStatusCompleted || cb.error != nil) {
                if (sc->error_log_count < 5) {
                    sc->error_log_count++;
                    std::fprintf(stderr, "[detroit-metalfx] ERROR cmdBuf status=%lu err=%s\n",
                                 static_cast<unsigned long>(cb.status),
                                 cb.error ? cb.error.localizedDescription.UTF8String : "nil");
                }
            }
            dispatch_semaphore_signal(sem);
        }];
        [cmdBuf commit];
        if (wait_completed) {
            [cmdBuf waitUntilCompleted];
        }
        return true;
    }
}

bool detroit_metalfx_present_direct_async(DetroitMetalFXScaler* sc,
                                          uint32_t image_index,
                                          void* mtl_command_queue,
                                          DetroitWaitFn wait_fn,
                                          void* wait_ctx) {
    if (!sc || image_index >= sc->image_count || !mtl_command_queue || !sc->present_queue || !sc->direct_layer) {
        return false;
    }

    dispatch_async(sc->present_queue, ^{
        @autoreleasepool {
            dispatch_semaphore_t sem = sc->slot_sems[image_index];
            if (wait_fn) {
                wait_fn(wait_ctx);
            }

            id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)mtl_command_queue;
            id<MTLTexture> src = sc->slot_textures[image_index];
            id<CAMetalDrawable> drawable = [sc->direct_layer nextDrawable];
            if (!queue || !src || !sc->scaler || !sc->mfx_private_dst || !drawable || !drawable.texture) {
                dispatch_semaphore_signal(sem);
                return;
            }

            id<MTLCommandBuffer> cmdBuf = [queue commandBuffer];
            if (!cmdBuf) {
                dispatch_semaphore_signal(sem);
                return;
            }
            cmdBuf.label = @"DetroitMetalFXDirectPresent";

            sc->scaler.colorTexture = src;
            sc->scaler.inputContentWidth = sc->render_w;
            sc->scaler.inputContentHeight = sc->render_h;
            sc->scaler.outputTexture = sc->mfx_private_dst;
            [sc->scaler encodeToCommandBuffer:cmdBuf];

            id<MTLTexture> dstTex = drawable.texture;
            NSUInteger cw = std::min<NSUInteger>(sc->out_w, dstTex.width);
            NSUInteger ch = std::min<NSUInteger>(sc->out_h, dstTex.height);
            id<MTLBlitCommandEncoder> blit = [cmdBuf blitCommandEncoder];
            if (blit && cw > 0 && ch > 0) {
                [blit copyFromTexture:sc->mfx_private_dst
                          sourceSlice:0
                          sourceLevel:0
                         sourceOrigin:MTLOriginMake(0, 0, 0)
                           sourceSize:MTLSizeMake(cw, ch, 1)
                            toTexture:dstTex
                     destinationSlice:0
                     destinationLevel:0
                    destinationOrigin:MTLOriginMake(0, 0, 0)];
                [blit endEncoding];
            }

            if (!sc->logged_first) {
                sc->logged_first = true;
                std::fprintf(stderr,
                             "[detroit-metalfx] DIRECT ASYNC Upscale active: %lux%lu -> %lux%lu (drawable %lux%lu)\n",
                             static_cast<unsigned long>(src.width),
                             static_cast<unsigned long>(src.height),
                             static_cast<unsigned long>(sc->out_w),
                             static_cast<unsigned long>(sc->out_h),
                             static_cast<unsigned long>(dstTex.width),
                             static_cast<unsigned long>(dstTex.height));
            }

            [cmdBuf presentDrawable:drawable];
            [cmdBuf addCompletedHandler:^(id<MTLCommandBuffer> _Nonnull cb) {
                if (cb.status != MTLCommandBufferStatusCompleted || cb.error != nil) {
                    if (sc->error_log_count < 5) {
                        sc->error_log_count++;
                        std::fprintf(stderr, "[detroit-metalfx] Direct ERROR cmdBuf status=%lu err=%s\n",
                                     static_cast<unsigned long>(cb.status),
                                     cb.error ? cb.error.localizedDescription.UTF8String : "nil");
                    }
                }
                dispatch_semaphore_signal(sem);
            }];
            [cmdBuf commit];
        }
    });
    return true;
}
