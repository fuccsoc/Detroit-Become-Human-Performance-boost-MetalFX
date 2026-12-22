// Detroit: Become Human macOS Vulkan Telemetry & Optimization Layer Proxy
// Sits transparently between Wine (winemac/winevulkan) and the real Vulkan ICD / Loader.
//
// Track A Optimization Passes (all toggleable via env vars for clean A/B benchmarking):
//   DETROIT_OPT_POOL_SCALE=<N>              Pre-size VkDescriptorPool allocations by Nx (eliminates OUT_OF_POOL_MEMORY storms)
//   DETROIT_OPT_SANITIZE_BLEND=1            Disable invalid blendEnable on integer VkFormat attachments (eliminates R32_UINT mvk-warn storms)
//   DETROIT_OPT_SKIP_PIPELINE_CACHE_LOAD=1  Skip loading huge VkPipelineCache.bin (test when .metallib disk cache is active)
//   DETROIT_OPT_SUBMIT_BATCH=1              Coalesce consecutive fence-less, semaphore-less vkQueueSubmit calls safely

#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_METAL_EXT 1
#define VK_USE_PLATFORM_MACOS_MVK 1
#include <vulkan/vulkan.h>

#include "detroit_metalfx.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <iomanip>
#include <mach/mach.h>
#include <memory>
#include <mutex>
#include <numeric>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#define EXPORT_VK extern "C" __attribute__((visibility("default")))

namespace {

using SteadyClock = std::chrono::steady_clock;

inline uint64_t now_ns() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            SteadyClock::now().time_since_epoch())
            .count());
}

inline bool is_integer_vk_format(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_R8_UINT:
        case VK_FORMAT_R8_SINT:
        case VK_FORMAT_R8G8_UINT:
        case VK_FORMAT_R8G8_SINT:
        case VK_FORMAT_R8G8B8_UINT:
        case VK_FORMAT_R8G8B8_SINT:
        case VK_FORMAT_B8G8R8_UINT:
        case VK_FORMAT_B8G8R8_SINT:
        case VK_FORMAT_R8G8B8A8_UINT:
        case VK_FORMAT_R8G8B8A8_SINT:
        case VK_FORMAT_B8G8R8A8_UINT:
        case VK_FORMAT_B8G8R8A8_SINT:
        case VK_FORMAT_A8B8G8R8_UINT_PACK32:
        case VK_FORMAT_A8B8G8R8_SINT_PACK32:
        case VK_FORMAT_A2R10G10B10_UINT_PACK32:
        case VK_FORMAT_A2R10G10B10_SINT_PACK32:
        case VK_FORMAT_A2B10G10R10_UINT_PACK32:
        case VK_FORMAT_A2B10G10R10_SINT_PACK32:
        case VK_FORMAT_R16_UINT:
        case VK_FORMAT_R16_SINT:
        case VK_FORMAT_R16G16_UINT:
        case VK_FORMAT_R16G16_SINT:
        case VK_FORMAT_R16G16B16_UINT:
        case VK_FORMAT_R16G16B16_SINT:
        case VK_FORMAT_R16G16B16A16_UINT:
        case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R32_UINT:
        case VK_FORMAT_R32_SINT:
        case VK_FORMAT_R32G32_UINT:
        case VK_FORMAT_R32G32_SINT:
        case VK_FORMAT_R32G32B32_UINT:
        case VK_FORMAT_R32G32B32_SINT:
        case VK_FORMAT_R32G32B32A32_UINT:
        case VK_FORMAT_R32G32B32A32_SINT:
        case VK_FORMAT_R64_UINT:
        case VK_FORMAT_R64_SINT:
        case VK_FORMAT_R64G64_UINT:
        case VK_FORMAT_R64G64_SINT:
        case VK_FORMAT_R64G64B64_UINT:
        case VK_FORMAT_R64G64B64_SINT:
        case VK_FORMAT_R64G64B64A64_UINT:
        case VK_FORMAT_R64G64B64A64_SINT:
            return true;
        default:
            return false;
    }
}

struct RenderPassInfo {
    // Per-subpass bitmask of color attachment indices whose VkFormat is integer (_UINT/_SINT)
    std::vector<uint32_t> subpass_int_color_masks;
};

struct DeviceDispatch {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    VkQueue primary_queue = VK_NULL_HANDLE;
    uint32_t graphics_queue_family = 0;
    bool has_metal_objects = false;
    bool has_ext_mem_metal = false;
    void* mtl_device = nullptr;
    void* standalone_mtl_queue = nullptr;
    std::mutex mtl_queue_mutex;
    std::unordered_map<VkQueue, void*> mtl_queues;

    PFN_vkGetDeviceProcAddr get_device_proc_addr = nullptr;
    PFN_vkDestroyDevice destroy_device = nullptr;
    PFN_vkGetDeviceQueue get_device_queue = nullptr;
    PFN_vkExportMetalObjectsEXT export_metal_objects = nullptr;
    PFN_vkGetMemoryMetalHandleEXT get_memory_metal_handle = nullptr;
    PFN_vkCreateImage create_image = nullptr;
    PFN_vkDestroyImage destroy_image = nullptr;
    PFN_vkGetImageMemoryRequirements get_image_memory_requirements = nullptr;
    PFN_vkAllocateMemory allocate_memory = nullptr;
    PFN_vkFreeMemory free_memory = nullptr;
    PFN_vkBindImageMemory bind_image_memory = nullptr;
    PFN_vkCreateCommandPool create_command_pool = nullptr;
    PFN_vkAllocateCommandBuffers allocate_command_buffers = nullptr;
    PFN_vkBeginCommandBuffer begin_command_buffer = nullptr;
    PFN_vkEndCommandBuffer end_command_buffer = nullptr;
    PFN_vkCmdPipelineBarrier cmd_pipeline_barrier = nullptr;
    PFN_vkCmdCopyImage cmd_copy_image = nullptr;
    PFN_vkCmdBlitImage cmd_blit_image = nullptr;
    PFN_vkCreateSemaphore create_semaphore = nullptr;
    PFN_vkDestroySemaphore destroy_semaphore = nullptr;
    PFN_vkCreateFence create_fence = nullptr;
    PFN_vkDestroyFence destroy_fence = nullptr;
    PFN_vkResetFences reset_fences = nullptr;
    PFN_vkCreateRenderPass create_render_pass = nullptr;
    PFN_vkCreateRenderPass2 create_render_pass2 = nullptr;
    PFN_vkCreateRenderPass2KHR create_render_pass2_khr = nullptr;
    PFN_vkDestroyRenderPass destroy_render_pass = nullptr;
    PFN_vkCreatePipelineCache create_pipeline_cache = nullptr;
    PFN_vkDestroyPipelineCache destroy_pipeline_cache = nullptr;
    PFN_vkGetPipelineCacheData get_pipeline_cache_data = nullptr;
    PFN_vkCreateShaderModule create_shader_module = nullptr;
    PFN_vkCreateGraphicsPipelines create_graphics_pipelines = nullptr;
    PFN_vkCreateComputePipelines create_compute_pipelines = nullptr;
    PFN_vkCreateDescriptorPool create_descriptor_pool = nullptr;
    PFN_vkAllocateDescriptorSets allocate_descriptor_sets = nullptr;
    PFN_vkQueueSubmit queue_submit = nullptr;
    PFN_vkQueuePresentKHR queue_present = nullptr;
    PFN_vkQueueWaitIdle queue_wait_idle = nullptr;
    PFN_vkDeviceWaitIdle device_wait_idle = nullptr;
    PFN_vkWaitForFences wait_for_fences = nullptr;
    PFN_vkGetFenceStatus get_fence_status = nullptr;
    PFN_vkGetQueryPoolResults get_query_pool_results = nullptr;
    PFN_vkResetCommandBuffer reset_command_buffer = nullptr;
    PFN_vkResetCommandPool reset_command_pool = nullptr;
    PFN_vkFreeCommandBuffers free_command_buffers = nullptr;
    PFN_vkDestroyCommandPool destroy_command_pool = nullptr;
    PFN_vkCreateSwapchainKHR create_swapchain = nullptr;
    PFN_vkDestroySwapchainKHR destroy_swapchain = nullptr;
    PFN_vkGetSwapchainImagesKHR get_swapchain_images = nullptr;
    PFN_vkAcquireNextImageKHR acquire_next_image = nullptr;
    PFN_vkAcquireNextImage2KHR acquire_next_image2 = nullptr;
    PFN_vkCmdDraw cmd_draw = nullptr;
    PFN_vkCmdDrawIndexed cmd_draw_indexed = nullptr;
    PFN_vkCmdDrawIndirect cmd_draw_indirect = nullptr;
    PFN_vkCmdDrawIndexedIndirect cmd_draw_indexed_indirect = nullptr;
    PFN_vkCmdDispatch cmd_dispatch = nullptr;
    PFN_vkCmdBindPipeline cmd_bind_pipeline = nullptr;
    PFN_vkCmdBindDescriptorSets cmd_bind_descriptor_sets = nullptr;
};

struct VirtualSwapchain {
    static constexpr uint32_t kRingSize = 2;
    VkDevice device = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR real_swapchain = VK_NULL_HANDLE;
    bool direct_present = false;
    DetroitMetalFXScaler* mfx = nullptr;
    std::vector<VkImage> images;
    std::vector<VkDeviceMemory> memories;
    std::vector<VkFence> slot_render_fences;
    std::vector<VkImage> real_images;
    VkImage upscaled_image = VK_NULL_HANDLE;
    VkDeviceMemory upscaled_memory = VK_NULL_HANDLE;
    VkCommandPool copy_pool = VK_NULL_HANDLE;
    VkCommandBuffer copy_cmds[kRingSize] = {};
    VkFence copy_fences[kRingSize] = {};
    VkFence render_done_fence = VK_NULL_HANDLE;
    VkSemaphore real_acquire_sems[kRingSize] = {};
    VkSemaphore real_present_sems[kRingSize] = {};
    std::vector<void*> retained_mtl_objs;
    uint32_t ring_idx = 0;
    uint32_t render_w = 0;
    uint32_t render_h = 0;
    uint32_t out_w = 0;
    uint32_t out_h = 0;
    uint32_t real_w = 0;
    uint32_t real_h = 0;
};

struct InstanceDispatch {
    VkInstance instance = VK_NULL_HANDLE;
    PFN_vkDestroyInstance destroy_instance = nullptr;
    PFN_vkCreateDevice create_device = nullptr;
};

struct FrameRecord {
    double timestamp_sec;
    double frametime_ms;
    uint32_t submits;
    uint32_t draws;
    uint32_t dispatches;
    uint32_t pipeline_binds;
    uint32_t desc_binds;
};

struct MemSample {
    double timestamp_sec;
    double phys_footprint_mb;
    double rss_mb;
    double compressed_mb;
};

struct TelemetryState {
    void* icd_handle = nullptr;
    PFN_vkGetInstanceProcAddr real_gipa = nullptr;
    PFN_vkGetDeviceProcAddr real_gdpa = nullptr;
    PFN_vkCreateInstance real_create_instance = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR real_get_surface_formats = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceFormats2KHR real_get_surface_formats2 = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR real_get_surface_caps = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR real_get_surface_caps2 = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties real_enum_dev_exts = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties real_get_phys_mem_props = nullptr;
    PFN_vkCreateMetalSurfaceEXT real_create_metal_surface = nullptr;
    PFN_vkCreateMacOSSurfaceMVK real_create_macos_surface = nullptr;
    PFN_vkDestroySurfaceKHR real_destroy_surface = nullptr;

    std::string icd_path;
    std::string out_dir;
    std::string run_label;
    bool draw_stats_enabled = false;
    bool inject_portability_enum = false;

    // Track A optimization knobs
    uint32_t opt_pool_scale = 1;
    bool opt_sanitize_blend = false;
    bool opt_skip_pipeline_cache_load = false;
    bool opt_fast_pcache_size = false;
    bool opt_noop_pcache_save = false;
    bool opt_submit_batch = false;
    bool opt_fix_hdr_formats = false;
    float opt_metalfx_scale = 0.0f;
    float opt_metalfx_out_scale = 1.5f;
    bool opt_metalfx_retina = false;

    // MetalFX virtual swapchain tracking
    std::mutex mfx_mutex;
    std::unordered_map<VkSurfaceKHR, std::pair<uint32_t, uint32_t>> surface_native_extents;
    std::unordered_map<VkSwapchainKHR, std::unique_ptr<VirtualSwapchain>> virtual_swapchains;
    std::atomic<uint64_t> metalfx_frames{0};

    // Fast vkGetPipelineCacheData(pData=nullptr) cache & no-op save header
    std::mutex pcache_size_mutex;
    std::unordered_map<VkPipelineCache, std::pair<uint64_t, size_t>> pcache_last_size;
    std::vector<uint8_t> empty_pcache_blob;
    std::atomic<uint64_t> pcache_size_hits{0};
    std::atomic<uint64_t> pcache_noop_saves{0};
    std::atomic<uint32_t> pool_log_count{0};

    uint64_t start_ns = 0;

    std::mutex map_mutex;
    std::unordered_map<VkInstance, InstanceDispatch> instances;
    std::unordered_map<VkDevice, DeviceDispatch> devices;
    std::atomic<DeviceDispatch*> primary_device{nullptr};

    // RenderPass format tracking for integer blend sanitization
    std::mutex rp_mutex;
    std::unordered_map<VkRenderPass, RenderPassInfo> render_passes;

    // Safe deferred submit batching per queue
    std::mutex submit_mutex;
    std::unordered_map<VkQueue, std::vector<VkCommandBuffer>> pending_cmdbufs;

    // Frame telemetry
    std::mutex frame_mutex;
    uint64_t last_present_ns = 0;
    std::vector<FrameRecord> frames;
    size_t flushed_frames = 0;

    // Per-frame live counters
    std::atomic<uint32_t> frame_submits{0};
    std::atomic<uint32_t> frame_draws{0};
    std::atomic<uint32_t> frame_dispatches{0};
    std::atomic<uint32_t> frame_pipeline_binds{0};
    std::atomic<uint32_t> frame_desc_binds{0};

    // Cumulative counters
    std::atomic<uint64_t> shader_module_count{0};
    std::atomic<uint64_t> shader_module_ns{0};
    std::atomic<uint64_t> shader_module_max_ns{0};

    std::atomic<uint64_t> gfx_pipe_calls{0};
    std::atomic<uint64_t> gfx_pipe_count{0};
    std::atomic<uint64_t> gfx_pipe_ns{0};
    std::atomic<uint64_t> gfx_pipe_max_ns{0};
    std::atomic<uint64_t> gfx_pipe_first_ns{0};
    std::atomic<uint64_t> gfx_pipe_last_ns{0};

    std::atomic<uint64_t> cmp_pipe_calls{0};
    std::atomic<uint64_t> cmp_pipe_count{0};
    std::atomic<uint64_t> cmp_pipe_ns{0};
    std::atomic<uint64_t> cmp_pipe_max_ns{0};

    std::atomic<uint64_t> pcache_create_calls{0};
    std::atomic<uint64_t> pcache_initial_bytes{0};
    std::atomic<uint64_t> pcache_create_ns{0};
    std::atomic<uint64_t> pcache_skipped_loads{0};
    std::atomic<uint64_t> pcache_save_calls{0};
    std::atomic<uint64_t> pcache_saved_bytes{0};
    std::atomic<uint64_t> pcache_save_ns{0};

    std::atomic<uint64_t> desc_pools_created{0};
    std::atomic<uint64_t> desc_pools_scaled{0};
    std::atomic<uint64_t> desc_sets_alloc_calls{0};
    std::atomic<uint64_t> desc_sets_allocated{0};
    std::atomic<uint64_t> desc_alloc_out_of_pool{0};
    std::atomic<uint64_t> desc_alloc_other_err{0};

    std::atomic<uint64_t> blend_states_sanitized{0};

    std::atomic<uint64_t> total_submits{0};
    std::atomic<uint64_t> submits_fenceless_semless{0};
    std::atomic<uint64_t> submits_with_fence{0};
    std::atomic<uint64_t> submits_with_sem{0};
    std::atomic<uint64_t> submits_coalesced{0};
    std::atomic<uint64_t> real_driver_submits{0};
    std::atomic<uint64_t> total_cmd_buffers{0};
    std::atomic<uint64_t> swapchains_created{0};
    std::atomic<uint32_t> last_swapchain_w{0};
    std::atomic<uint32_t> last_swapchain_h{0};
    std::atomic<uint64_t> total_draws{0};
    std::atomic<uint64_t> total_dispatches{0};

    // Memory samples
    std::mutex mem_mutex;
    std::vector<MemSample> mem_samples;
    size_t flushed_mem = 0;

    std::atomic<bool> sampler_running{false};
    std::thread sampler_thread;
    std::once_flag init_once;
    std::mutex flush_mutex;

    void update_max(std::atomic<uint64_t>& target, uint64_t val) {
        uint64_t prev = target.load(std::memory_order_relaxed);
        while (val > prev && !target.compare_exchange_weak(prev, val, std::memory_order_relaxed)) {
        }
    }

    void sample_memory() {
        task_vm_info_data_t vm_info{};
        mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
        if (task_info(mach_task_self(), TASK_VM_INFO,
                      reinterpret_cast<task_info_t>(&vm_info), &count) == KERN_SUCCESS) {
            constexpr double kMB = 1024.0 * 1024.0;
            MemSample s{};
            s.timestamp_sec = static_cast<double>(now_ns() - start_ns) / 1e9;
            s.phys_footprint_mb = static_cast<double>(vm_info.phys_footprint) / kMB;
            s.rss_mb = static_cast<double>(vm_info.resident_size) / kMB;
            s.compressed_mb = static_cast<double>(vm_info.compressed) / kMB;
            std::lock_guard<std::mutex> lk(mem_mutex);
            mem_samples.push_back(s);
        }
    }

    static std::string json_escape(const std::string& in) {
        std::string out;
        out.reserve(in.size() + 8);
        for (char c : in) {
            if (c == '\\') out += "\\\\";
            else if (c == '"') out += "\\\"";
            else if (c == '\n') out += "\\n";
            else out += c;
        }
        return out;
    }

    void flush_metrics() {
        if (out_dir.empty()) return;
        std::lock_guard<std::mutex> flk(flush_mutex);

        std::vector<FrameRecord> frames_copy;
        {
            std::lock_guard<std::mutex> lk(frame_mutex);
            if (frames.size() > flushed_frames) {
                std::string csv_path = out_dir + "/frametimes.csv";
                bool write_hdr = (flushed_frames == 0);
                std::ofstream ofs(csv_path, std::ios::app);
                if (ofs) {
                    if (write_hdr) {
                        ofs << "frame_idx,timestamp_sec,frametime_ms,submits,draws,dispatches,pipeline_binds,desc_binds\n";
                    }
                    ofs << std::fixed << std::setprecision(4);
                    for (size_t i = flushed_frames; i < frames.size(); ++i) {
                        const auto& f = frames[i];
                        ofs << i << "," << f.timestamp_sec << "," << f.frametime_ms << ","
                            << f.submits << "," << f.draws << "," << f.dispatches << ","
                            << f.pipeline_binds << "," << f.desc_binds << "\n";
                    }
                    flushed_frames = frames.size();
                }
            }
            frames_copy = frames;
        }

        std::vector<MemSample> mem_copy;
        {
            std::lock_guard<std::mutex> lk(mem_mutex);
            if (mem_samples.size() > flushed_mem) {
                std::string mem_path = out_dir + "/memory.csv";
                bool write_hdr = (flushed_mem == 0);
                std::ofstream ofs(mem_path, std::ios::app);
                if (ofs) {
                    if (write_hdr) {
                        ofs << "timestamp_sec,phys_footprint_mb,rss_mb,compressed_mb\n";
                    }
                    ofs << std::fixed << std::setprecision(2);
                    for (size_t i = flushed_mem; i < mem_samples.size(); ++i) {
                        const auto& m = mem_samples[i];
                        ofs << m.timestamp_sec << "," << m.phys_footprint_mb << ","
                            << m.rss_mb << "," << m.compressed_mb << "\n";
                    }
                    flushed_mem = mem_samples.size();
                }
            }
            mem_copy = mem_samples;
        }

        double avg_ms = 0.0, min_ms = 0.0, max_ms = 0.0;
        double p50_ms = 0.0, p95_ms = 0.0, p99_ms = 0.0, p999_ms = 0.0;
        double avg_fps = 0.0, median_fps = 0.0, low_1pct_fps = 0.0, low_01pct_fps = 0.0;
        uint64_t hitches_33 = 0, hitches_50 = 0, hitches_100 = 0;

        std::vector<double> fts;
        fts.reserve(frames_copy.size());
        for (const auto& f : frames_copy) {
            if (f.frametime_ms > 0.0) {
                fts.push_back(f.frametime_ms);
                if (f.frametime_ms > 33.333) ++hitches_33;
                if (f.frametime_ms > 50.0) ++hitches_50;
                if (f.frametime_ms > 100.0) ++hitches_100;
            }
        }
        if (!fts.empty()) {
            std::sort(fts.begin(), fts.end());
            double sum = std::accumulate(fts.begin(), fts.end(), 0.0);
            avg_ms = sum / static_cast<double>(fts.size());
            min_ms = fts.front();
            max_ms = fts.back();
            auto pct = [&](double q) -> double {
                size_t idx = static_cast<size_t>(std::ceil(q * static_cast<double>(fts.size())));
                if (idx > 0) --idx;
                if (idx >= fts.size()) idx = fts.size() - 1;
                return fts[idx];
            };
            p50_ms = pct(0.50);
            p95_ms = pct(0.95);
            p99_ms = pct(0.99);
            p999_ms = pct(0.999);
            avg_fps = (avg_ms > 0.0) ? (1000.0 / avg_ms) : 0.0;
            median_fps = (p50_ms > 0.0) ? (1000.0 / p50_ms) : 0.0;

            size_t n1 = std::max<size_t>(1, fts.size() / 100);
            double sum1 = std::accumulate(fts.end() - n1, fts.end(), 0.0);
            low_1pct_fps = (sum1 > 0.0) ? (1000.0 / (sum1 / static_cast<double>(n1))) : 0.0;

            size_t n01 = std::max<size_t>(1, fts.size() / 1000);
            double sum01 = std::accumulate(fts.end() - n01, fts.end(), 0.0);
            low_01pct_fps = (sum01 > 0.0) ? (1000.0 / (sum01 / static_cast<double>(n01))) : 0.0;
        }

        double peak_fp = 0.0, avg_fp = 0.0, peak_rss = 0.0;
        if (!mem_copy.empty()) {
            double sum_fp = 0.0;
            for (const auto& m : mem_copy) {
                if (m.phys_footprint_mb > peak_fp) peak_fp = m.phys_footprint_mb;
                if (m.rss_mb > peak_rss) peak_rss = m.rss_mb;
                sum_fp += m.phys_footprint_mb;
            }
            avg_fp = sum_fp / static_cast<double>(mem_copy.size());
        }

        double elapsed_sec = static_cast<double>(now_ns() - start_ns) / 1e9;
        uint64_t g_first = gfx_pipe_first_ns.load();
        uint64_t g_last = gfx_pipe_last_ns.load();
        double pipe_span_sec = (g_first > 0 && g_last >= g_first)
            ? static_cast<double>(g_last - g_first) / 1e9
            : 0.0;

        std::string tmp_path = out_dir + "/summary.json.tmp";
        std::string final_path = out_dir + "/summary.json";
        std::ofstream js(tmp_path);
        if (js) {
            js << std::fixed << std::setprecision(3);
            js << "{\n";
            js << "  \"run_label\": \"" << json_escape(run_label) << "\",\n";
            js << "  \"real_vk_icd\": \"" << json_escape(icd_path) << "\",\n";
            js << "  \"elapsed_sec\": " << elapsed_sec << ",\n";
            js << "  \"optimizations\": {\n";
            js << "    \"pool_scale\": " << opt_pool_scale << ",\n";
            js << "    \"sanitize_blend\": " << (opt_sanitize_blend ? "true" : "false") << ",\n";
            js << "    \"skip_pipeline_cache_load\": " << (opt_skip_pipeline_cache_load ? "true" : "false") << ",\n";
            js << "    \"fast_pcache_size\": " << (opt_fast_pcache_size ? "true" : "false") << ",\n";
            js << "    \"noop_pcache_save\": " << (opt_noop_pcache_save ? "true" : "false") << ",\n";
            js << "    \"submit_batch\": " << (opt_submit_batch ? "true" : "false") << ",\n";
            js << "    \"desc_pools_scaled\": " << desc_pools_scaled.load() << ",\n";
            js << "    \"blend_states_sanitized\": " << blend_states_sanitized.load() << ",\n";
            js << "    \"submits_coalesced\": " << submits_coalesced.load() << ",\n";
            js << "    \"pcache_skipped_loads\": " << pcache_skipped_loads.load() << ",\n";
            js << "    \"pcache_size_hits\": " << pcache_size_hits.load() << ",\n";
            js << "    \"pcache_noop_saves\": " << pcache_noop_saves.load() << ",\n";
            js << "    \"metalfx_scale\": " << opt_metalfx_scale << ",\n";
            js << "    \"metalfx_retina\": " << (opt_metalfx_retina ? "true" : "false") << ",\n";
            js << "    \"metalfx_frames\": " << metalfx_frames.load() << "\n";
            js << "  },\n";
            js << "  \"swapchain\": {\n";
            js << "    \"created_count\": " << swapchains_created.load() << ",\n";
            js << "    \"last_width\": " << last_swapchain_w.load() << ",\n";
            js << "    \"last_height\": " << last_swapchain_h.load() << "\n";
            js << "  },\n";
            js << "  \"frames\": {\n";
            js << "    \"total_presented\": " << frames_copy.size() << ",\n";
            js << "    \"measured_intervals\": " << fts.size() << ",\n";
            js << "    \"avg_fps\": " << avg_fps << ",\n";
            js << "    \"median_fps\": " << median_fps << ",\n";
            js << "    \"low_1pct_fps\": " << low_1pct_fps << ",\n";
            js << "    \"low_01pct_fps\": " << low_01pct_fps << ",\n";
            js << "    \"frametime_ms\": {\n";
            js << "      \"min\": " << min_ms << ",\n";
            js << "      \"avg\": " << avg_ms << ",\n";
            js << "      \"p50\": " << p50_ms << ",\n";
            js << "      \"p95\": " << p95_ms << ",\n";
            js << "      \"p99\": " << p99_ms << ",\n";
            js << "      \"p99_9\": " << p999_ms << ",\n";
            js << "      \"max\": " << max_ms << "\n";
            js << "    },\n";
            js << "    \"hitches_gt_33ms\": " << hitches_33 << ",\n";
            js << "    \"hitches_gt_50ms\": " << hitches_50 << ",\n";
            js << "    \"hitches_gt_100ms\": " << hitches_100 << "\n";
            js << "  },\n";
            js << "  \"shaders_and_pipelines\": {\n";
            js << "    \"pipeline_cache_create_calls\": " << pcache_create_calls.load() << ",\n";
            js << "    \"pipeline_cache_initial_mb\": " << (static_cast<double>(pcache_initial_bytes.load()) / (1024.0 * 1024.0)) << ",\n";
            js << "    \"pipeline_cache_create_ms\": " << (static_cast<double>(pcache_create_ns.load()) / 1e6) << ",\n";
            js << "    \"pipeline_cache_save_calls\": " << pcache_save_calls.load() << ",\n";
            js << "    \"pipeline_cache_saved_mb\": " << (static_cast<double>(pcache_saved_bytes.load()) / (1024.0 * 1024.0)) << ",\n";
            js << "    \"pipeline_cache_save_ms\": " << (static_cast<double>(pcache_save_ns.load()) / 1e6) << ",\n";
            js << "    \"shader_modules_created\": " << shader_module_count.load() << ",\n";
            js << "    \"shader_modules_total_ms\": " << (static_cast<double>(shader_module_ns.load()) / 1e6) << ",\n";
            js << "    \"shader_modules_max_ms\": " << (static_cast<double>(shader_module_max_ns.load()) / 1e6) << ",\n";
            js << "    \"graphics_pipeline_calls\": " << gfx_pipe_calls.load() << ",\n";
            js << "    \"graphics_pipelines_created\": " << gfx_pipe_count.load() << ",\n";
            js << "    \"graphics_pipelines_cpu_total_ms\": " << (static_cast<double>(gfx_pipe_ns.load()) / 1e6) << ",\n";
            js << "    \"graphics_pipelines_max_ms\": " << (static_cast<double>(gfx_pipe_max_ns.load()) / 1e6) << ",\n";
            js << "    \"graphics_pipelines_wall_span_sec\": " << pipe_span_sec << ",\n";
            js << "    \"compute_pipeline_calls\": " << cmp_pipe_calls.load() << ",\n";
            js << "    \"compute_pipelines_created\": " << cmp_pipe_count.load() << ",\n";
            js << "    \"compute_pipelines_cpu_total_ms\": " << (static_cast<double>(cmp_pipe_ns.load()) / 1e6) << ",\n";
            js << "    \"compute_pipelines_max_ms\": " << (static_cast<double>(cmp_pipe_max_ns.load()) / 1e6) << "\n";
            js << "  },\n";
            js << "  \"vulkan_activity\": {\n";
            js << "    \"descriptor_pools_created\": " << desc_pools_created.load() << ",\n";
            js << "    \"descriptor_alloc_calls\": " << desc_sets_alloc_calls.load() << ",\n";
            js << "    \"descriptor_sets_allocated\": " << desc_sets_allocated.load() << ",\n";
            js << "    \"descriptor_alloc_out_of_pool\": " << desc_alloc_out_of_pool.load() << ",\n";
            js << "    \"descriptor_alloc_other_err\": " << desc_alloc_other_err.load() << ",\n";
            js << "    \"queue_submits\": " << total_submits.load() << ",\n";
            js << "    \"real_driver_submits\": " << real_driver_submits.load() << ",\n";
            js << "    \"submits_fenceless_semless\": " << submits_fenceless_semless.load() << ",\n";
            js << "    \"submits_with_fence\": " << submits_with_fence.load() << ",\n";
            js << "    \"submits_with_sem\": " << submits_with_sem.load() << ",\n";
            js << "    \"cmd_buffers_submitted\": " << total_cmd_buffers.load() << ",\n";
            js << "    \"total_draws\": " << total_draws.load() << ",\n";
            js << "    \"total_dispatches\": " << total_dispatches.load() << "\n";
            js << "  },\n";
            js << "  \"memory_mb\": {\n";
            js << "    \"samples\": " << mem_copy.size() << ",\n";
            js << "    \"peak_phys_footprint\": " << peak_fp << ",\n";
            js << "    \"avg_phys_footprint\": " << avg_fp << ",\n";
            js << "    \"peak_rss\": " << peak_rss << "\n";
            js << "  }\n";
            js << "}\n";
            js.close();
            std::rename(tmp_path.c_str(), final_path.c_str());
        }
    }

    void ensure_init() {
        std::call_once(init_once, [this]() {
            start_ns = now_ns();
            const char* env_icd = std::getenv("DETROIT_REAL_VK_ICD");
            icd_path = (env_icd && env_icd[0]) ? env_icd : "/usr/local/lib/libMoltenVK.dylib";

            const char* env_out = std::getenv("DETROIT_TELEMETRY_DIR");
            if (env_out && env_out[0]) out_dir = env_out;

            const char* env_label = std::getenv("DETROIT_RUN_LABEL");
            run_label = (env_label && env_label[0]) ? env_label : "unnamed";

            const char* env_draw = std::getenv("DETROIT_TELEMETRY_DRAW_STATS");
            draw_stats_enabled = (env_draw && std::strcmp(env_draw, "1") == 0);

            const char* env_port = std::getenv("DETROIT_INJECT_PORTABILITY_ENUM");
            inject_portability_enum = (env_port && std::strcmp(env_port, "1") == 0);

            if (const char* env_pool = std::getenv("DETROIT_OPT_POOL_SCALE")) {
                int v = std::atoi(env_pool);
                if (v >= 1 && v <= 16) opt_pool_scale = static_cast<uint32_t>(v);
            }
            if (const char* env_blend = std::getenv("DETROIT_OPT_SANITIZE_BLEND")) {
                opt_sanitize_blend = (std::strcmp(env_blend, "1") == 0);
            }
            if (const char* env_skip_pc = std::getenv("DETROIT_OPT_SKIP_PIPELINE_CACHE_LOAD")) {
                opt_skip_pipeline_cache_load = (std::strcmp(env_skip_pc, "1") == 0);
            }
            if (const char* env_fast_pc = std::getenv("DETROIT_OPT_FAST_PCACHE_SIZE")) {
                opt_fast_pcache_size = (std::strcmp(env_fast_pc, "1") == 0);
            }
            if (const char* env_noop_pc = std::getenv("DETROIT_OPT_NOOP_PCACHE_SAVE")) {
                opt_noop_pcache_save = (std::strcmp(env_noop_pc, "1") == 0);
            }
            if (const char* env_batch = std::getenv("DETROIT_OPT_SUBMIT_BATCH")) {
                opt_submit_batch = (std::strcmp(env_batch, "1") == 0);
            }
            if (const char* env_hdr = std::getenv("DETROIT_OPT_FIX_HDR_FORMATS")) {
                opt_fix_hdr_formats = (std::strcmp(env_hdr, "1") == 0);
            }
            if (const char* env_mfx = std::getenv("DETROIT_METALFX_SCALE")) {
                float sc = std::strtof(env_mfx, nullptr);
                if (sc >= 0.45f && sc <= 1.0f) opt_metalfx_scale = sc;
            }
            if (const char* env_ret = std::getenv("DETROIT_METALFX_RETINA")) {
                opt_metalfx_retina = (std::strcmp(env_ret, "1") == 0);
            }
            if (const char* env_os = std::getenv("DETROIT_METALFX_OUT_SCALE")) {
                float os = std::strtof(env_os, nullptr);
                if (os >= 1.0f && os <= 2.5f) opt_metalfx_out_scale = os;
            }

            icd_handle = dlopen(icd_path.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!icd_handle) {
                std::fprintf(stderr, "[detroit-vk-proxy] FATAL: dlopen('%s') failed: %s\n",
                             icd_path.c_str(), dlerror());
                return;
            }

            real_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                dlsym(icd_handle, "vkGetInstanceProcAddr"));
            real_gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
                dlsym(icd_handle, "vkGetDeviceProcAddr"));
            if (real_gipa) {
                real_create_instance = reinterpret_cast<PFN_vkCreateInstance>(
                    real_gipa(VK_NULL_HANDLE, "vkCreateInstance"));
            }

            std::fprintf(stderr,
                         "[detroit-vk-proxy] Init: icd=%s opts[pool_scale=%u sanitize_blend=%d skip_pcache=%d noop_pcache_save=%d submit_batch=%d metalfx=%.2f retina=%d] draw_stats=%d port_enum=%d\n",
                         icd_path.c_str(), opt_pool_scale,
                         opt_sanitize_blend ? 1 : 0,
                         opt_skip_pipeline_cache_load ? 1 : 0,
                         opt_noop_pcache_save ? 1 : 0,
                         opt_submit_batch ? 1 : 0,
                         opt_metalfx_scale,
                         opt_metalfx_retina ? 1 : 0,
                         draw_stats_enabled ? 1 : 0,
                         inject_portability_enum ? 1 : 0);

            if (!out_dir.empty()) {
                sampler_running.store(true);
                sampler_thread = std::thread([this]() {
                    int tick = 0;
                    while (sampler_running.load()) {
                        sample_memory();
                        if ((++tick % 5) == 0) {
                            flush_metrics();
                        }
                        for (int i = 0; i < 10 && sampler_running.load(); ++i) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        }
                    }
                });
            }
        });
    }

    ~TelemetryState() {
        sampler_running.store(false);
        if (sampler_thread.joinable()) {
            sampler_thread.join();
        }
        sample_memory();
        flush_metrics();
    }
};

TelemetryState& state() {
    static TelemetryState s;
    return s;
}

DeviceDispatch* get_device_dispatch(VkDevice device) {
    auto& st = state();
    DeviceDispatch* fast = st.primary_device.load(std::memory_order_acquire);
    if (fast && (fast->device == device || device == VK_NULL_HANDLE)) {
        return fast;
    }
    std::lock_guard<std::mutex> lk(st.map_mutex);
    auto it = st.devices.find(device);
    return (it != st.devices.end()) ? &it->second : fast;
}

// Flush pending batched command buffers for a specific queue (or all queues if queue == VK_NULL_HANDLE)
void flush_pending_submits(VkQueue queue) {
    auto& st = state();
    if (!st.opt_submit_batch) return;
    auto* dd = get_device_dispatch(VK_NULL_HANDLE);
    if (!dd || !dd->queue_submit) return;

    std::vector<std::pair<VkQueue, std::vector<VkCommandBuffer>>> to_flush;
    {
        std::lock_guard<std::mutex> lk(st.submit_mutex);
        if (queue != VK_NULL_HANDLE) {
            auto it = st.pending_cmdbufs.find(queue);
            if (it != st.pending_cmdbufs.end() && !it->second.empty()) {
                to_flush.emplace_back(it->first, std::move(it->second));
                it->second.clear();
            }
        } else {
            for (auto& kv : st.pending_cmdbufs) {
                if (!kv.second.empty()) {
                    to_flush.emplace_back(kv.first, std::move(kv.second));
                    kv.second.clear();
                }
            }
        }
    }

    for (auto& item : to_flush) {
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = static_cast<uint32_t>(item.second.size());
        si.pCommandBuffers = item.second.data();
        st.real_driver_submits.fetch_add(1, std::memory_order_relaxed);
        dd->queue_submit(item.first, 1, &si, VK_NULL_HANDLE);
    }
}

// --- Hooked Vulkan Functions ---

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateInstance(
    const VkInstanceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkInstance* pInstance) {
    auto& st = state();
    st.ensure_init();
    if (!st.real_create_instance) return VK_ERROR_INITIALIZATION_FAILED;

    VkInstanceCreateInfo modified{};
    std::vector<const char*> exts;
    const VkInstanceCreateInfo* info_to_use = pCreateInfo;

    if (st.inject_portability_enum && pCreateInfo) {
        modified = *pCreateInfo;
        modified.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        bool has_port = false;
        for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {
            exts.push_back(pCreateInfo->ppEnabledExtensionNames[i]);
            if (std::strcmp(pCreateInfo->ppEnabledExtensionNames[i],
                            VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0) {
                has_port = true;
            }
        }
        if (!has_port) {
            exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        }
        modified.enabledExtensionCount = static_cast<uint32_t>(exts.size());
        modified.ppEnabledExtensionNames = exts.data();
        info_to_use = &modified;
    }

    VkResult res = st.real_create_instance(info_to_use, pAllocator, pInstance);
    if (res == VK_SUCCESS && pInstance && *pInstance) {
        InstanceDispatch id{};
        id.instance = *pInstance;
        id.destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(
            st.real_gipa(*pInstance, "vkDestroyInstance"));
        id.create_device = reinterpret_cast<PFN_vkCreateDevice>(
            st.real_gipa(*pInstance, "vkCreateDevice"));
        if (!st.real_get_surface_formats) {
            st.real_get_surface_formats = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(
                st.real_gipa(*pInstance, "vkGetPhysicalDeviceSurfaceFormatsKHR"));
        }
        if (!st.real_get_surface_formats2) {
            st.real_get_surface_formats2 = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormats2KHR>(
                st.real_gipa(*pInstance, "vkGetPhysicalDeviceSurfaceFormats2KHR"));
        }
        if (!st.real_get_surface_caps) {
            st.real_get_surface_caps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
                st.real_gipa(*pInstance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
        }
        if (!st.real_get_surface_caps2) {
            st.real_get_surface_caps2 = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
                st.real_gipa(*pInstance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
        }
        if (!st.real_enum_dev_exts) {
            st.real_enum_dev_exts = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
                st.real_gipa(*pInstance, "vkEnumerateDeviceExtensionProperties"));
        }
        if (!st.real_get_phys_mem_props) {
            st.real_get_phys_mem_props = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
                st.real_gipa(*pInstance, "vkGetPhysicalDeviceMemoryProperties"));
        }
        if (!st.real_create_metal_surface) {
            st.real_create_metal_surface = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(
                st.real_gipa(*pInstance, "vkCreateMetalSurfaceEXT"));
        }
        if (!st.real_create_macos_surface) {
            st.real_create_macos_surface = reinterpret_cast<PFN_vkCreateMacOSSurfaceMVK>(
                st.real_gipa(*pInstance, "vkCreateMacOSSurfaceMVK"));
        }
        if (!st.real_destroy_surface) {
            st.real_destroy_surface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(
                st.real_gipa(*pInstance, "vkDestroySurfaceKHR"));
        }
        std::lock_guard<std::mutex> lk(st.map_mutex);
        st.instances[*pInstance] = id;
    }
    return res;
}

VKAPI_ATTR void VKAPI_CALL proxy_vkDestroyInstance(
    VkInstance instance,
    const VkAllocationCallbacks* pAllocator) {
    auto& st = state();
    PFN_vkDestroyInstance fn = nullptr;
    {
        std::lock_guard<std::mutex> lk(st.map_mutex);
        auto it = st.instances.find(instance);
        if (it != st.instances.end()) {
            fn = it->second.destroy_instance;
            st.instances.erase(it);
        }
    }
    st.flush_metrics();
    if (fn) fn(instance, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDevice* pDevice) {
    auto& st = state();
    PFN_vkCreateDevice fn = nullptr;
    {
        std::lock_guard<std::mutex> lk(st.map_mutex);
        for (const auto& kv : st.instances) {
            if (kv.second.create_device) {
                fn = kv.second.create_device;
                break;
            }
        }
    }
    if (!fn) return VK_ERROR_INITIALIZATION_FAILED;

    bool enable_metal_objects = false;
    bool enable_ext_mem_metal = false;
    VkDeviceCreateInfo mod_ci{};
    std::vector<const char*> dev_exts;
    VkExportMetalObjectCreateInfoEXT exp_dev_info{};
    VkExportMetalObjectCreateInfoEXT exp_queue_info{};
    const VkDeviceCreateInfo* ci_to_use = pCreateInfo;

    if (st.opt_metalfx_scale > 0.0f && pCreateInfo && st.real_enum_dev_exts) {
        uint32_t ext_cnt = 0;
        if (st.real_enum_dev_exts(physicalDevice, nullptr, &ext_cnt, nullptr) == VK_SUCCESS && ext_cnt > 0) {
            std::vector<VkExtensionProperties> props(ext_cnt);
            if (st.real_enum_dev_exts(physicalDevice, nullptr, &ext_cnt, props.data()) == VK_SUCCESS) {
                for (const auto& ep : props) {
                    if (std::strcmp(ep.extensionName, VK_EXT_METAL_OBJECTS_EXTENSION_NAME) == 0) {
                        enable_metal_objects = true;
                    } else if (std::strcmp(ep.extensionName, VK_EXT_EXTERNAL_MEMORY_METAL_EXTENSION_NAME) == 0) {
                        enable_ext_mem_metal = true;
                    }
                }
            }
        }
        if (enable_metal_objects) {
            enable_ext_mem_metal = false;
            mod_ci = *pCreateInfo;
            bool already = false;
            for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {
                dev_exts.push_back(pCreateInfo->ppEnabledExtensionNames[i]);
                if (std::strcmp(pCreateInfo->ppEnabledExtensionNames[i], VK_EXT_METAL_OBJECTS_EXTENSION_NAME) == 0) {
                    already = true;
                }
            }
            if (!already) {
                dev_exts.push_back(VK_EXT_METAL_OBJECTS_EXTENSION_NAME);
            }
            mod_ci.enabledExtensionCount = static_cast<uint32_t>(dev_exts.size());
            mod_ci.ppEnabledExtensionNames = dev_exts.data();
            exp_queue_info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT;
            exp_queue_info.pNext = mod_ci.pNext;
            exp_queue_info.exportObjectType = VK_EXPORT_METAL_OBJECT_TYPE_METAL_COMMAND_QUEUE_BIT_EXT;
            exp_dev_info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT;
            exp_dev_info.pNext = &exp_queue_info;
            exp_dev_info.exportObjectType = VK_EXPORT_METAL_OBJECT_TYPE_METAL_DEVICE_BIT_EXT;
            mod_ci.pNext = &exp_dev_info;
            ci_to_use = &mod_ci;
        } else if (enable_ext_mem_metal) {
            mod_ci = *pCreateInfo;
            bool already = false;
            for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {
                dev_exts.push_back(pCreateInfo->ppEnabledExtensionNames[i]);
                if (std::strcmp(pCreateInfo->ppEnabledExtensionNames[i], VK_EXT_EXTERNAL_MEMORY_METAL_EXTENSION_NAME) == 0) {
                    already = true;
                }
            }
            if (!already) {
                dev_exts.push_back(VK_EXT_EXTERNAL_MEMORY_METAL_EXTENSION_NAME);
            }
            mod_ci.enabledExtensionCount = static_cast<uint32_t>(dev_exts.size());
            mod_ci.ppEnabledExtensionNames = dev_exts.data();
            ci_to_use = &mod_ci;
        } else {
            std::fprintf(stderr, "[detroit-metalfx] Backend does not advertise VK_EXT_metal_objects or VK_EXT_external_memory_metal; MetalFX proxy disabled\n");
        }
    }

    VkResult res = fn(physicalDevice, ci_to_use, pAllocator, pDevice);
    if (res == VK_SUCCESS && pDevice && *pDevice) {
        std::lock_guard<std::mutex> lk(st.map_mutex);
        auto& dd = st.devices[*pDevice];
        dd.device = *pDevice;
        dd.physical_device = physicalDevice;
        dd.has_metal_objects = enable_metal_objects;
        dd.has_ext_mem_metal = enable_ext_mem_metal;
        PFN_vkGetDeviceProcAddr gdpa = st.real_gdpa;
        if (!gdpa) {
            for (const auto& kv : st.instances) {
                gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
                    st.real_gipa(kv.first, "vkGetDeviceProcAddr"));
                if (gdpa) break;
            }
        }
        dd.get_device_proc_addr = gdpa;
        if (gdpa) {
            dd.destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(gdpa(*pDevice, "vkDestroyDevice"));
            dd.get_device_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(*pDevice, "vkGetDeviceQueue"));
            dd.export_metal_objects = reinterpret_cast<PFN_vkExportMetalObjectsEXT>(gdpa(*pDevice, "vkExportMetalObjectsEXT"));
            dd.get_memory_metal_handle = reinterpret_cast<PFN_vkGetMemoryMetalHandleEXT>(gdpa(*pDevice, "vkGetMemoryMetalHandleEXT"));
            dd.create_image = reinterpret_cast<PFN_vkCreateImage>(gdpa(*pDevice, "vkCreateImage"));
            dd.destroy_image = reinterpret_cast<PFN_vkDestroyImage>(gdpa(*pDevice, "vkDestroyImage"));
            dd.get_image_memory_requirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(gdpa(*pDevice, "vkGetImageMemoryRequirements"));
            dd.allocate_memory = reinterpret_cast<PFN_vkAllocateMemory>(gdpa(*pDevice, "vkAllocateMemory"));
            dd.free_memory = reinterpret_cast<PFN_vkFreeMemory>(gdpa(*pDevice, "vkFreeMemory"));
            dd.bind_image_memory = reinterpret_cast<PFN_vkBindImageMemory>(gdpa(*pDevice, "vkBindImageMemory"));
            dd.create_command_pool = reinterpret_cast<PFN_vkCreateCommandPool>(gdpa(*pDevice, "vkCreateCommandPool"));
            dd.allocate_command_buffers = reinterpret_cast<PFN_vkAllocateCommandBuffers>(gdpa(*pDevice, "vkAllocateCommandBuffers"));
            dd.begin_command_buffer = reinterpret_cast<PFN_vkBeginCommandBuffer>(gdpa(*pDevice, "vkBeginCommandBuffer"));
            dd.end_command_buffer = reinterpret_cast<PFN_vkEndCommandBuffer>(gdpa(*pDevice, "vkEndCommandBuffer"));
            dd.cmd_pipeline_barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(gdpa(*pDevice, "vkCmdPipelineBarrier"));
            dd.cmd_copy_image = reinterpret_cast<PFN_vkCmdCopyImage>(gdpa(*pDevice, "vkCmdCopyImage"));
            dd.cmd_blit_image = reinterpret_cast<PFN_vkCmdBlitImage>(gdpa(*pDevice, "vkCmdBlitImage"));
            dd.create_semaphore = reinterpret_cast<PFN_vkCreateSemaphore>(gdpa(*pDevice, "vkCreateSemaphore"));
            dd.destroy_semaphore = reinterpret_cast<PFN_vkDestroySemaphore>(gdpa(*pDevice, "vkDestroySemaphore"));
            dd.create_fence = reinterpret_cast<PFN_vkCreateFence>(gdpa(*pDevice, "vkCreateFence"));
            dd.destroy_fence = reinterpret_cast<PFN_vkDestroyFence>(gdpa(*pDevice, "vkDestroyFence"));
            dd.reset_fences = reinterpret_cast<PFN_vkResetFences>(gdpa(*pDevice, "vkResetFences"));
            dd.create_render_pass = reinterpret_cast<PFN_vkCreateRenderPass>(gdpa(*pDevice, "vkCreateRenderPass"));
            dd.create_render_pass2 = reinterpret_cast<PFN_vkCreateRenderPass2>(gdpa(*pDevice, "vkCreateRenderPass2"));
            dd.create_render_pass2_khr = reinterpret_cast<PFN_vkCreateRenderPass2KHR>(gdpa(*pDevice, "vkCreateRenderPass2KHR"));
            dd.destroy_render_pass = reinterpret_cast<PFN_vkDestroyRenderPass>(gdpa(*pDevice, "vkDestroyRenderPass"));
            dd.create_pipeline_cache = reinterpret_cast<PFN_vkCreatePipelineCache>(gdpa(*pDevice, "vkCreatePipelineCache"));
            dd.destroy_pipeline_cache = reinterpret_cast<PFN_vkDestroyPipelineCache>(gdpa(*pDevice, "vkDestroyPipelineCache"));
            dd.get_pipeline_cache_data = reinterpret_cast<PFN_vkGetPipelineCacheData>(gdpa(*pDevice, "vkGetPipelineCacheData"));
            dd.create_shader_module = reinterpret_cast<PFN_vkCreateShaderModule>(gdpa(*pDevice, "vkCreateShaderModule"));
            dd.create_graphics_pipelines = reinterpret_cast<PFN_vkCreateGraphicsPipelines>(gdpa(*pDevice, "vkCreateGraphicsPipelines"));
            dd.create_compute_pipelines = reinterpret_cast<PFN_vkCreateComputePipelines>(gdpa(*pDevice, "vkCreateComputePipelines"));
            dd.create_descriptor_pool = reinterpret_cast<PFN_vkCreateDescriptorPool>(gdpa(*pDevice, "vkCreateDescriptorPool"));
            dd.allocate_descriptor_sets = reinterpret_cast<PFN_vkAllocateDescriptorSets>(gdpa(*pDevice, "vkAllocateDescriptorSets"));
            dd.queue_submit = reinterpret_cast<PFN_vkQueueSubmit>(gdpa(*pDevice, "vkQueueSubmit"));
            dd.queue_present = reinterpret_cast<PFN_vkQueuePresentKHR>(gdpa(*pDevice, "vkQueuePresentKHR"));
            dd.queue_wait_idle = reinterpret_cast<PFN_vkQueueWaitIdle>(gdpa(*pDevice, "vkQueueWaitIdle"));
            dd.device_wait_idle = reinterpret_cast<PFN_vkDeviceWaitIdle>(gdpa(*pDevice, "vkDeviceWaitIdle"));
            dd.wait_for_fences = reinterpret_cast<PFN_vkWaitForFences>(gdpa(*pDevice, "vkWaitForFences"));
            dd.get_fence_status = reinterpret_cast<PFN_vkGetFenceStatus>(gdpa(*pDevice, "vkGetFenceStatus"));
            dd.get_query_pool_results = reinterpret_cast<PFN_vkGetQueryPoolResults>(gdpa(*pDevice, "vkGetQueryPoolResults"));
            dd.reset_command_buffer = reinterpret_cast<PFN_vkResetCommandBuffer>(gdpa(*pDevice, "vkResetCommandBuffer"));
            dd.reset_command_pool = reinterpret_cast<PFN_vkResetCommandPool>(gdpa(*pDevice, "vkResetCommandPool"));
            dd.free_command_buffers = reinterpret_cast<PFN_vkFreeCommandBuffers>(gdpa(*pDevice, "vkFreeCommandBuffers"));
            dd.destroy_command_pool = reinterpret_cast<PFN_vkDestroyCommandPool>(gdpa(*pDevice, "vkDestroyCommandPool"));
            dd.create_swapchain = reinterpret_cast<PFN_vkCreateSwapchainKHR>(gdpa(*pDevice, "vkCreateSwapchainKHR"));
            dd.destroy_swapchain = reinterpret_cast<PFN_vkDestroySwapchainKHR>(gdpa(*pDevice, "vkDestroySwapchainKHR"));
            dd.get_swapchain_images = reinterpret_cast<PFN_vkGetSwapchainImagesKHR>(gdpa(*pDevice, "vkGetSwapchainImagesKHR"));
            dd.acquire_next_image = reinterpret_cast<PFN_vkAcquireNextImageKHR>(gdpa(*pDevice, "vkAcquireNextImageKHR"));
            dd.acquire_next_image2 = reinterpret_cast<PFN_vkAcquireNextImage2KHR>(gdpa(*pDevice, "vkAcquireNextImage2KHR"));
            dd.cmd_draw = reinterpret_cast<PFN_vkCmdDraw>(gdpa(*pDevice, "vkCmdDraw"));
            dd.cmd_draw_indexed = reinterpret_cast<PFN_vkCmdDrawIndexed>(gdpa(*pDevice, "vkCmdDrawIndexed"));
            dd.cmd_draw_indirect = reinterpret_cast<PFN_vkCmdDrawIndirect>(gdpa(*pDevice, "vkCmdDrawIndirect"));
            dd.cmd_draw_indexed_indirect = reinterpret_cast<PFN_vkCmdDrawIndexedIndirect>(gdpa(*pDevice, "vkCmdDrawIndexedIndirect"));
            dd.cmd_dispatch = reinterpret_cast<PFN_vkCmdDispatch>(gdpa(*pDevice, "vkCmdDispatch"));
            dd.cmd_bind_pipeline = reinterpret_cast<PFN_vkCmdBindPipeline>(gdpa(*pDevice, "vkCmdBindPipeline"));
            dd.cmd_bind_descriptor_sets = reinterpret_cast<PFN_vkCmdBindDescriptorSets>(gdpa(*pDevice, "vkCmdBindDescriptorSets"));

            if (dd.get_device_queue && pCreateInfo && pCreateInfo->queueCreateInfoCount > 0) {
                dd.graphics_queue_family = pCreateInfo->pQueueCreateInfos[0].queueFamilyIndex;
                dd.get_device_queue(*pDevice, dd.graphics_queue_family, 0, &dd.primary_queue);
            }
            if (dd.has_metal_objects && dd.export_metal_objects) {
                VkExportMetalDeviceInfoEXT dev_out{};
                dev_out.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_DEVICE_INFO_EXT;
                VkExportMetalObjectsInfoEXT objs{};
                objs.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
                objs.pNext = &dev_out;
                dd.export_metal_objects(*pDevice, &objs);
                dd.mtl_device = dev_out.mtlDevice;
                std::fprintf(stderr, "[detroit-metalfx] Exported MTLDevice=%p (scale=%.2f retina=%d)\n",
                             dd.mtl_device, st.opt_metalfx_scale, st.opt_metalfx_retina ? 1 : 0);
            } else if (dd.has_ext_mem_metal && dd.get_memory_metal_handle) {
                dd.mtl_device = detroit_metalfx_create_default_device();
                dd.standalone_mtl_queue = detroit_metalfx_create_command_queue(dd.mtl_device);
                std::fprintf(stderr, "[detroit-metalfx] Using VK_EXT_external_memory_metal (KosmicKrisp) MTLDevice=%p queue=%p (scale=%.2f retina=%d)\n",
                             dd.mtl_device, dd.standalone_mtl_queue, st.opt_metalfx_scale, st.opt_metalfx_retina ? 1 : 0);
            }
        }
        st.primary_device.store(&dd, std::memory_order_release);
    }
    return res;
}

VKAPI_ATTR void VKAPI_CALL proxy_vkDestroyDevice(
    VkDevice device,
    const VkAllocationCallbacks* pAllocator) {
    flush_pending_submits(VK_NULL_HANDLE);
    auto& st = state();
    PFN_vkDestroyDevice fn = nullptr;
    {
        std::lock_guard<std::mutex> lk(st.map_mutex);
        auto it = st.devices.find(device);
        if (it != st.devices.end()) {
            fn = it->second.destroy_device;
            if (st.primary_device.load() == &it->second) {
                st.primary_device.store(nullptr);
            }
            st.devices.erase(it);
        }
    }
    st.flush_metrics();
    if (fn) fn(device, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateRenderPass(
    VkDevice device,
    const VkRenderPassCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkRenderPass* pRenderPass) {
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->create_render_pass) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = dd->create_render_pass(device, pCreateInfo, pAllocator, pRenderPass);
    if (res == VK_SUCCESS && pCreateInfo && pRenderPass && *pRenderPass && state().opt_sanitize_blend) {
        RenderPassInfo rpi;
        rpi.subpass_int_color_masks.resize(pCreateInfo->subpassCount, 0);
        for (uint32_t s = 0; s < pCreateInfo->subpassCount; ++s) {
            const auto& sp = pCreateInfo->pSubpasses[s];
            uint32_t mask = 0;
            for (uint32_t c = 0; c < sp.colorAttachmentCount && c < 32; ++c) {
                uint32_t att = sp.pColorAttachments[c].attachment;
                if (att != VK_ATTACHMENT_UNUSED && att < pCreateInfo->attachmentCount) {
                    if (is_integer_vk_format(pCreateInfo->pAttachments[att].format)) {
                        mask |= (1u << c);
                    }
                }
            }
            rpi.subpass_int_color_masks[s] = mask;
        }
        std::lock_guard<std::mutex> lk(state().rp_mutex);
        state().render_passes[*pRenderPass] = std::move(rpi);
    }
    return res;
}

template <typename FnT>
VkResult record_render_pass2(
    FnT fn,
    VkDevice device,
    const VkRenderPassCreateInfo2* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkRenderPass* pRenderPass) {
    if (!fn) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = fn(device, pCreateInfo, pAllocator, pRenderPass);
    if (res == VK_SUCCESS && pCreateInfo && pRenderPass && *pRenderPass && state().opt_sanitize_blend) {
        RenderPassInfo rpi;
        rpi.subpass_int_color_masks.resize(pCreateInfo->subpassCount, 0);
        for (uint32_t s = 0; s < pCreateInfo->subpassCount; ++s) {
            const auto& sp = pCreateInfo->pSubpasses[s];
            uint32_t mask = 0;
            for (uint32_t c = 0; c < sp.colorAttachmentCount && c < 32; ++c) {
                uint32_t att = sp.pColorAttachments[c].attachment;
                if (att != VK_ATTACHMENT_UNUSED && att < pCreateInfo->attachmentCount) {
                    if (is_integer_vk_format(pCreateInfo->pAttachments[att].format)) {
                        mask |= (1u << c);
                    }
                }
            }
            rpi.subpass_int_color_masks[s] = mask;
        }
        std::lock_guard<std::mutex> lk(state().rp_mutex);
        state().render_passes[*pRenderPass] = std::move(rpi);
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateRenderPass2(
    VkDevice device,
    const VkRenderPassCreateInfo2* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkRenderPass* pRenderPass) {
    auto* dd = get_device_dispatch(device);
    return record_render_pass2(dd ? dd->create_render_pass2 : nullptr, device, pCreateInfo, pAllocator, pRenderPass);
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateRenderPass2KHR(
    VkDevice device,
    const VkRenderPassCreateInfo2* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkRenderPass* pRenderPass) {
    auto* dd = get_device_dispatch(device);
    return record_render_pass2(dd ? dd->create_render_pass2_khr : nullptr, device, pCreateInfo, pAllocator, pRenderPass);
}

VKAPI_ATTR void VKAPI_CALL proxy_vkDestroyRenderPass(
    VkDevice device,
    VkRenderPass renderPass,
    const VkAllocationCallbacks* pAllocator) {
    if (renderPass != VK_NULL_HANDLE && state().opt_sanitize_blend) {
        std::lock_guard<std::mutex> lk(state().rp_mutex);
        state().render_passes.erase(renderPass);
    }
    auto* dd = get_device_dispatch(device);
    if (dd && dd->destroy_render_pass) dd->destroy_render_pass(device, renderPass, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreatePipelineCache(
    VkDevice device,
    const VkPipelineCacheCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkPipelineCache* pPipelineCache) {
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->create_pipeline_cache) return VK_ERROR_INITIALIZATION_FAILED;
    auto& st = state();

    VkPipelineCacheCreateInfo modified{};
    const VkPipelineCacheCreateInfo* info_to_use = pCreateInfo;
    size_t init_bytes = pCreateInfo ? pCreateInfo->initialDataSize : 0;

    if (st.opt_skip_pipeline_cache_load && pCreateInfo && pCreateInfo->initialDataSize > 0) {
        modified = *pCreateInfo;
        modified.initialDataSize = 0;
        modified.pInitialData = nullptr;
        info_to_use = &modified;
        st.pcache_skipped_loads.fetch_add(1, std::memory_order_relaxed);
    }

    uint64_t t0 = now_ns();
    VkResult res = dd->create_pipeline_cache(device, info_to_use, pAllocator, pPipelineCache);
    uint64_t dt = now_ns() - t0;

    st.pcache_create_calls.fetch_add(1, std::memory_order_relaxed);
    st.pcache_initial_bytes.fetch_add(init_bytes, std::memory_order_relaxed);
    st.pcache_create_ns.fetch_add(dt, std::memory_order_relaxed);
    if (init_bytes > 1024 * 1024) {
        std::fprintf(stderr, "[detroit-vk-proxy] vkCreatePipelineCache(initial=%.1f MB, skipped=%d) took %.1f ms\n",
                     static_cast<double>(init_bytes) / (1024.0 * 1024.0),
                     (info_to_use == &modified) ? 1 : 0,
                     static_cast<double>(dt) / 1e6);
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkGetPipelineCacheData(
    VkDevice device,
    VkPipelineCache pipelineCache,
    size_t* pDataSize,
    void* pData) {
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->get_pipeline_cache_data) return VK_ERROR_INITIALIZATION_FAILED;
    auto& st = state();

    // On KosmicKrisp, shaders are persistently cached in Mesa disk_cache + MTL4Archive.
    // Returning a valid empty driver pipeline cache header eliminates gigabytes of synchronous
    // VkPipelineCache.bin serialization stalls and prevents Detroit's 2 GB CorruptedCache reset.
    if (st.opt_noop_pcache_save && pDataSize != nullptr) {
        std::vector<uint8_t> hdr;
        {
            std::lock_guard<std::mutex> lk(st.pcache_size_mutex);
            if (st.empty_pcache_blob.empty() && dd->create_pipeline_cache) {
                VkPipelineCacheCreateInfo empty_ci{};
                empty_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
                VkPipelineCache tmp_pc = VK_NULL_HANDLE;
                if (dd->create_pipeline_cache(device, &empty_ci, nullptr, &tmp_pc) == VK_SUCCESS && tmp_pc != VK_NULL_HANDLE) {
                    size_t sz = 0;
                    if (dd->get_pipeline_cache_data(device, tmp_pc, &sz, nullptr) == VK_SUCCESS && sz > 0 && sz <= 4096) {
                        std::vector<uint8_t> buf(sz);
                        if (dd->get_pipeline_cache_data(device, tmp_pc, &sz, buf.data()) == VK_SUCCESS && sz > 0) {
                            buf.resize(sz);
                            st.empty_pcache_blob = std::move(buf);
                        }
                    }
                    if (dd->destroy_pipeline_cache) {
                        dd->destroy_pipeline_cache(device, tmp_pc, nullptr);
                    }
                }
            }
            hdr = st.empty_pcache_blob;
        }
        if (!hdr.empty()) {
            st.pcache_save_calls.fetch_add(1, std::memory_order_relaxed);
            st.pcache_noop_saves.fetch_add(1, std::memory_order_relaxed);
            if (pData == nullptr) {
                *pDataSize = hdr.size();
                return VK_SUCCESS;
            }
            if (*pDataSize < hdr.size()) {
                *pDataSize = 0;
                return VK_INCOMPLETE;
            }
            std::memcpy(pData, hdr.data(), hdr.size());
            *pDataSize = hdr.size();
            st.pcache_saved_bytes.fetch_add(hdr.size(), std::memory_order_relaxed);
            return VK_SUCCESS;
        }
    }

    // Detroit polls vkGetPipelineCacheData(..., pData=nullptr) thousands of times during scene loads
    // just to inspect size; cache the queried size for 10 seconds to avoid repeated cache serialization/locking.
    if (st.opt_fast_pcache_size && pData == nullptr && pDataSize != nullptr) {
        uint64_t now = now_ns();
        std::lock_guard<std::mutex> lk(st.pcache_size_mutex);
        auto it = st.pcache_last_size.find(pipelineCache);
        if (it != st.pcache_last_size.end() && (now - it->second.first) < 10000000000ULL) {
            *pDataSize = it->second.second;
            st.pcache_size_hits.fetch_add(1, std::memory_order_relaxed);
            st.pcache_save_calls.fetch_add(1, std::memory_order_relaxed);
            return VK_SUCCESS;
        }
    }

    uint64_t t0 = now_ns();
    VkResult res = dd->get_pipeline_cache_data(device, pipelineCache, pDataSize, pData);
    uint64_t dt = now_ns() - t0;
    st.pcache_save_calls.fetch_add(1, std::memory_order_relaxed);
    st.pcache_save_ns.fetch_add(dt, std::memory_order_relaxed);
    if (res == VK_SUCCESS && pDataSize) {
        if (pData) {
            st.pcache_saved_bytes.fetch_add(*pDataSize, std::memory_order_relaxed);
        } else if (st.opt_fast_pcache_size) {
            std::lock_guard<std::mutex> lk(st.pcache_size_mutex);
            st.pcache_last_size[pipelineCache] = {now_ns(), *pDataSize};
        }
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateShaderModule(
    VkDevice device,
    const VkShaderModuleCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkShaderModule* pShaderModule) {
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->create_shader_module) return VK_ERROR_INITIALIZATION_FAILED;
    uint64_t t0 = now_ns();
    VkResult res = dd->create_shader_module(device, pCreateInfo, pAllocator, pShaderModule);
    uint64_t dt = now_ns() - t0;
    auto& st = state();
    st.shader_module_count.fetch_add(1, std::memory_order_relaxed);
    st.shader_module_ns.fetch_add(dt, std::memory_order_relaxed);
    st.update_max(st.shader_module_max_ns, dt);
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateGraphicsPipelines(
    VkDevice device,
    VkPipelineCache pipelineCache,
    uint32_t createInfoCount,
    const VkGraphicsPipelineCreateInfo* pCreateInfos,
    const VkAllocationCallbacks* pAllocator,
    VkPipeline* pPipelines) {
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->create_graphics_pipelines) return VK_ERROR_INITIALIZATION_FAILED;
    auto& st = state();

    const VkGraphicsPipelineCreateInfo* infos_to_use = pCreateInfos;
    std::vector<VkGraphicsPipelineCreateInfo> mod_infos;
    std::vector<VkPipelineColorBlendStateCreateInfo> mod_blends;
    std::vector<std::vector<VkPipelineColorBlendAttachmentState>> mod_atts;

    if (st.opt_sanitize_blend && pCreateInfos && createInfoCount > 0) {
        bool any_modified = false;
        for (uint32_t i = 0; i < createInfoCount; ++i) {
            const auto& ci = pCreateInfos[i];
            if (!ci.pColorBlendState || ci.pColorBlendState->attachmentCount == 0 || !ci.pColorBlendState->pAttachments) {
                continue;
            }
            uint32_t int_mask = 0;
            if (ci.renderPass != VK_NULL_HANDLE) {
                std::lock_guard<std::mutex> lk(st.rp_mutex);
                auto it = st.render_passes.find(ci.renderPass);
                if (it != st.render_passes.end() && ci.subpass < it->second.subpass_int_color_masks.size()) {
                    int_mask = it->second.subpass_int_color_masks[ci.subpass];
                }
            }
            if (int_mask == 0) continue;

            bool needs_fix = false;
            for (uint32_t c = 0; c < ci.pColorBlendState->attachmentCount && c < 32; ++c) {
                if ((int_mask & (1u << c)) && ci.pColorBlendState->pAttachments[c].blendEnable == VK_TRUE) {
                    needs_fix = true;
                    break;
                }
            }
            if (!needs_fix) continue;

            if (!any_modified) {
                any_modified = true;
                mod_infos.assign(pCreateInfos, pCreateInfos + createInfoCount);
                mod_blends.reserve(createInfoCount);
                mod_atts.reserve(createInfoCount);
            }
            mod_blends.push_back(*ci.pColorBlendState);
            mod_atts.emplace_back(
                ci.pColorBlendState->pAttachments,
                ci.pColorBlendState->pAttachments + ci.pColorBlendState->attachmentCount);
            auto& atts = mod_atts.back();
            uint64_t fixed = 0;
            for (uint32_t c = 0; c < atts.size() && c < 32; ++c) {
                if ((int_mask & (1u << c)) && atts[c].blendEnable == VK_TRUE) {
                    atts[c].blendEnable = VK_FALSE;
                    ++fixed;
                }
            }
            mod_blends.back().pAttachments = atts.data();
            mod_infos[i].pColorBlendState = &mod_blends.back();
            st.blend_states_sanitized.fetch_add(fixed, std::memory_order_relaxed);
        }
        if (any_modified) {
            infos_to_use = mod_infos.data();
        }
    }

    uint64_t t0 = now_ns();
    VkResult res = dd->create_graphics_pipelines(
        device, pipelineCache, createInfoCount, infos_to_use, pAllocator, pPipelines);
    uint64_t t1 = now_ns();
    uint64_t dt = t1 - t0;

    st.gfx_pipe_calls.fetch_add(1, std::memory_order_relaxed);
    st.gfx_pipe_count.fetch_add(createInfoCount, std::memory_order_relaxed);
    st.gfx_pipe_ns.fetch_add(dt, std::memory_order_relaxed);
    st.update_max(st.gfx_pipe_max_ns, dt);
    uint64_t expected = 0;
    st.gfx_pipe_first_ns.compare_exchange_strong(expected, t0, std::memory_order_relaxed);
    st.gfx_pipe_last_ns.store(t1, std::memory_order_relaxed);
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateComputePipelines(
    VkDevice device,
    VkPipelineCache pipelineCache,
    uint32_t createInfoCount,
    const VkComputePipelineCreateInfo* pCreateInfos,
    const VkAllocationCallbacks* pAllocator,
    VkPipeline* pPipelines) {
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->create_compute_pipelines) return VK_ERROR_INITIALIZATION_FAILED;
    uint64_t t0 = now_ns();
    VkResult res = dd->create_compute_pipelines(
        device, pipelineCache, createInfoCount, pCreateInfos, pAllocator, pPipelines);
    uint64_t dt = now_ns() - t0;
    auto& st = state();
    st.cmp_pipe_calls.fetch_add(1, std::memory_order_relaxed);
    st.cmp_pipe_count.fetch_add(createInfoCount, std::memory_order_relaxed);
    st.cmp_pipe_ns.fetch_add(dt, std::memory_order_relaxed);
    st.update_max(st.cmp_pipe_max_ns, dt);
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateDescriptorPool(
    VkDevice device,
    const VkDescriptorPoolCreateInfo* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkDescriptorPool* pDescriptorPool) {
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->create_descriptor_pool) return VK_ERROR_INITIALIZATION_FAILED;
    auto& st = state();

    VkDescriptorPoolCreateInfo modified{};
    std::vector<VkDescriptorPoolSize> mod_sizes;
    const VkDescriptorPoolCreateInfo* info_to_use = pCreateInfo;

    if (pCreateInfo && st.pool_log_count.fetch_add(1, std::memory_order_relaxed) < 8) {
        std::fprintf(stderr, "[detroit-vk-proxy] vkCreateDescriptorPool maxSets=%u poolSizeCount=%u flags=0x%x sizes=[",
                     pCreateInfo->maxSets, pCreateInfo->poolSizeCount, pCreateInfo->flags);
        for (uint32_t i = 0; i < pCreateInfo->poolSizeCount && i < 6; ++i) {
            std::fprintf(stderr, "%s%u:%u", i ? "," : "",
                         static_cast<uint32_t>(pCreateInfo->pPoolSizes[i].type),
                         pCreateInfo->pPoolSizes[i].descriptorCount);
        }
        std::fprintf(stderr, "]\n");
    }

    if (st.opt_pool_scale > 1 && pCreateInfo && pCreateInfo->maxSets > 0 && pCreateInfo->maxSets < 262144) {
        modified = *pCreateInfo;
        uint64_t scaled_sets = static_cast<uint64_t>(pCreateInfo->maxSets) * st.opt_pool_scale;
        modified.maxSets = static_cast<uint32_t>(std::min<uint64_t>(scaled_sets, 262144ULL));
        if (pCreateInfo->poolSizeCount > 0 && pCreateInfo->pPoolSizes) {
            mod_sizes.assign(pCreateInfo->pPoolSizes, pCreateInfo->pPoolSizes + pCreateInfo->poolSizeCount);
            for (auto& ps : mod_sizes) {
                if (ps.descriptorCount > 0 && ps.descriptorCount < 262144) {
                    uint64_t sc = static_cast<uint64_t>(ps.descriptorCount) * st.opt_pool_scale;
                    if (sc < 64) sc = 64;
                    ps.descriptorCount = static_cast<uint32_t>(std::min<uint64_t>(sc, 524288ULL));
                }
            }
            modified.pPoolSizes = mod_sizes.data();
        }
        info_to_use = &modified;
        st.desc_pools_scaled.fetch_add(1, std::memory_order_relaxed);
    }

    VkResult res = dd->create_descriptor_pool(device, info_to_use, pAllocator, pDescriptorPool);
    if (res == VK_SUCCESS) {
        st.desc_pools_created.fetch_add(1, std::memory_order_relaxed);
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkAllocateDescriptorSets(
    VkDevice device,
    const VkDescriptorSetAllocateInfo* pAllocateInfo,
    VkDescriptorSet* pDescriptorSets) {
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->allocate_descriptor_sets) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = dd->allocate_descriptor_sets(device, pAllocateInfo, pDescriptorSets);
    auto& st = state();
    st.desc_sets_alloc_calls.fetch_add(1, std::memory_order_relaxed);
    if (res == VK_SUCCESS && pAllocateInfo) {
        st.desc_sets_allocated.fetch_add(pAllocateInfo->descriptorSetCount, std::memory_order_relaxed);
    } else if (res == VK_ERROR_OUT_OF_POOL_MEMORY || res == VK_ERROR_FRAGMENTED_POOL) {
        st.desc_alloc_out_of_pool.fetch_add(1, std::memory_order_relaxed);
    } else if (res != VK_SUCCESS) {
        st.desc_alloc_other_err.fetch_add(1, std::memory_order_relaxed);
    }
    return res;
}

bool is_broken_hdr_surface_pair(VkFormat /*fmt*/, VkColorSpaceKHR cs) {
    // Detroit creates BGRA8Unorm VkImageViews on its swapchain images even when
    // HDR=true in GraphicOptions.JSON, so:
    //  - Pairing (B8G8R8A8_SRGB, HDR10_ST2084) causes macOS to apply PQ curve
    //    on top of sRGB without EDR (wildly too bright / too dark lighting!).
    //  - Pairing (R16G16B16A16_SFLOAT, HDR10_ST2084) asserts in Metal because
    //    Detroit still creates an MTLPixelFormatBGRA8Unorm texture view on it!
    // Filtering out HDR10 PQ/HLG makes Detroit cleanly select
    // (B8G8R8A8_SRGB, SRGB_NONLINEAR_KHR) with accurate lighting and 0 crashes.
    return (cs == VK_COLOR_SPACE_HDR10_ST2084_EXT ||
            cs == VK_COLOR_SPACE_HDR10_HLG_EXT);
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkGetPhysicalDeviceSurfaceFormatsKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    uint32_t* pSurfaceFormatCount,
    VkSurfaceFormatKHR* pSurfaceFormats) {
    auto& st = state();
    auto fn = st.real_get_surface_formats;
    if (!fn) return VK_ERROR_INITIALIZATION_FAILED;
    if (!st.opt_fix_hdr_formats || !pSurfaceFormatCount) {
        return fn(physicalDevice, surface, pSurfaceFormatCount, pSurfaceFormats);
    }
    uint32_t raw_count = 0;
    VkResult res = fn(physicalDevice, surface, &raw_count, nullptr);
    if (res != VK_SUCCESS || raw_count == 0) {
        if (pSurfaceFormatCount) *pSurfaceFormatCount = raw_count;
        return res;
    }
    std::vector<VkSurfaceFormatKHR> raw(raw_count);
    res = fn(physicalDevice, surface, &raw_count, raw.data());
    if (res != VK_SUCCESS && res != VK_INCOMPLETE) return res;

    std::vector<VkSurfaceFormatKHR> filtered;
    filtered.reserve(raw_count);
    for (uint32_t i = 0; i < raw_count; ++i) {
        if (!is_broken_hdr_surface_pair(raw[i].format, raw[i].colorSpace)) {
            filtered.push_back(raw[i]);
        }
    }
    if (!pSurfaceFormats) {
        std::fprintf(stderr, "[detroit-vk-proxy] SurfaceFormatsKHR: raw=%u -> filtered=%zu\n",
                     raw_count, filtered.size());
        *pSurfaceFormatCount = static_cast<uint32_t>(filtered.size());
        return VK_SUCCESS;
    }
    uint32_t to_copy = std::min<uint32_t>(*pSurfaceFormatCount, static_cast<uint32_t>(filtered.size()));
    std::memcpy(pSurfaceFormats, filtered.data(), to_copy * sizeof(VkSurfaceFormatKHR));
    *pSurfaceFormatCount = to_copy;
    return (to_copy < filtered.size()) ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkGetPhysicalDeviceSurfaceFormats2KHR(
    VkPhysicalDevice physicalDevice,
    const VkPhysicalDeviceSurfaceInfo2KHR* pSurfaceInfo,
    uint32_t* pSurfaceFormatCount,
    VkSurfaceFormat2KHR* pSurfaceFormats) {
    auto& st = state();
    auto fn = st.real_get_surface_formats2;
    if (!fn) return VK_ERROR_INITIALIZATION_FAILED;
    if (!st.opt_fix_hdr_formats || !pSurfaceFormatCount) {
        return fn(physicalDevice, pSurfaceInfo, pSurfaceFormatCount, pSurfaceFormats);
    }
    uint32_t raw_count = 0;
    VkResult res = fn(physicalDevice, pSurfaceInfo, &raw_count, nullptr);
    if (res != VK_SUCCESS || raw_count == 0) {
        if (pSurfaceFormatCount) *pSurfaceFormatCount = raw_count;
        return res;
    }
    std::vector<VkSurfaceFormat2KHR> raw(raw_count);
    for (auto& f : raw) {
        f.sType = VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR;
        f.pNext = nullptr;
    }
    res = fn(physicalDevice, pSurfaceInfo, &raw_count, raw.data());
    if (res != VK_SUCCESS && res != VK_INCOMPLETE) return res;

    std::vector<VkSurfaceFormat2KHR> filtered;
    filtered.reserve(raw_count);
    for (uint32_t i = 0; i < raw_count; ++i) {
        if (!is_broken_hdr_surface_pair(raw[i].surfaceFormat.format, raw[i].surfaceFormat.colorSpace)) {
            filtered.push_back(raw[i]);
        }
    }
    if (!pSurfaceFormats) {
        std::fprintf(stderr, "[detroit-vk-proxy] SurfaceFormatsKHR: raw=%u -> filtered=%zu\n",
                     raw_count, filtered.size());
        *pSurfaceFormatCount = static_cast<uint32_t>(filtered.size());
        return VK_SUCCESS;
    }
    uint32_t to_copy = std::min<uint32_t>(*pSurfaceFormatCount, static_cast<uint32_t>(filtered.size()));
    for (uint32_t i = 0; i < to_copy; ++i) {
        pSurfaceFormats[i].surfaceFormat = filtered[i].surfaceFormat;
    }
    *pSurfaceFormatCount = to_copy;
    return (to_copy < filtered.size()) ? VK_INCOMPLETE : VK_SUCCESS;
}

inline uint32_t align2_u32(uint32_t v) {
    return std::max<uint32_t>(2, (v + 1u) & ~1u);
}

void maybe_scale_surface_caps(VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR* caps) {
    auto& st = state();
    if (!caps || st.opt_metalfx_scale <= 0.0f) return;
    if (caps->currentExtent.width == 0xFFFFFFFFu || caps->currentExtent.width < 800 || caps->currentExtent.height < 450) {
        return;
    }
    if (!detroit_metalfx_has_surface(surface)) return;

    uint32_t true_w = caps->currentExtent.width;
    uint32_t true_h = caps->currentExtent.height;
    {
        std::lock_guard<std::mutex> lk(st.mfx_mutex);
        st.surface_native_extents[surface] = {true_w, true_h};
    }

    if (st.opt_metalfx_scale < 0.999f) {
        uint32_t rw = align2_u32(static_cast<uint32_t>(std::lround(static_cast<double>(true_w) * st.opt_metalfx_scale)));
        uint32_t rh = align2_u32(static_cast<uint32_t>(std::lround(static_cast<double>(true_h) * st.opt_metalfx_scale)));
        std::fprintf(stderr, "[detroit-metalfx] SurfaceCaps scaled: %ux%u -> %ux%u (scale=%.2f)\n",
                     true_w, true_h, rw, rh, st.opt_metalfx_scale);
        caps->currentExtent.width = rw;
        caps->currentExtent.height = rh;
        if (caps->minImageExtent.width > rw) caps->minImageExtent.width = rw;
        if (caps->minImageExtent.height > rh) caps->minImageExtent.height = rh;
        if (caps->maxImageExtent.width > rw) caps->maxImageExtent.width = rw;
        if (caps->maxImageExtent.height > rh) caps->maxImageExtent.height = rh;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
    VkPhysicalDevice physicalDevice,
    VkSurfaceKHR surface,
    VkSurfaceCapabilitiesKHR* pSurfaceCapabilities) {
    auto& st = state();
    auto fn = st.real_get_surface_caps;
    if (!fn) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = fn(physicalDevice, surface, pSurfaceCapabilities);
    if (res == VK_SUCCESS) {
        maybe_scale_surface_caps(surface, pSurfaceCapabilities);
    }
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkGetPhysicalDeviceSurfaceCapabilities2KHR(
    VkPhysicalDevice physicalDevice,
    const VkPhysicalDeviceSurfaceInfo2KHR* pSurfaceInfo,
    VkSurfaceCapabilities2KHR* pSurfaceCapabilities) {
    auto& st = state();
    auto fn = st.real_get_surface_caps2;
    if (!fn) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = fn(physicalDevice, pSurfaceInfo, pSurfaceCapabilities);
    if (res == VK_SUCCESS && pSurfaceInfo && pSurfaceCapabilities) {
        maybe_scale_surface_caps(pSurfaceInfo->surface, &pSurfaceCapabilities->surfaceCapabilities);
    }
    return res;
}

uint32_t find_device_local_mem_type(DeviceDispatch* dd, uint32_t type_bits) {
    auto& st = state();
    if (!dd || !dd->physical_device || !st.real_get_phys_mem_props) return 0;
    VkPhysicalDeviceMemoryProperties mp{};
    st.real_get_phys_mem_props(dd->physical_device, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            return i;
        }
    }
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if (type_bits & (1u << i)) return i;
    }
    return 0;
}

void* get_or_export_mtl_queue(DeviceDispatch* dd, VkQueue queue) {
    if (!dd || !dd->has_metal_objects || !dd->export_metal_objects || queue == VK_NULL_HANDLE) return nullptr;
    std::lock_guard<std::mutex> lk(dd->mtl_queue_mutex);
    auto it = dd->mtl_queues.find(queue);
    if (it != dd->mtl_queues.end()) return it->second;
    VkExportMetalCommandQueueInfoEXT qinfo{};
    qinfo.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_COMMAND_QUEUE_INFO_EXT;
    qinfo.queue = queue;
    VkExportMetalObjectsInfoEXT objs{};
    objs.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
    objs.pNext = &qinfo;
    dd->export_metal_objects(dd->device, &objs);
    if (qinfo.mtlCommandQueue) {
        dd->mtl_queues[queue] = qinfo.mtlCommandQueue;
    }
    return qinfo.mtlCommandQueue;
}

void destroy_virtual_swapchain_resources(DeviceDispatch* dd, VirtualSwapchain& vsc) {
    if (vsc.mfx) {
        detroit_metalfx_destroy_scaler(vsc.mfx);
        vsc.mfx = nullptr;
    }
    for (void* obj : vsc.retained_mtl_objs) {
        detroit_metalfx_release_obj(obj);
    }
    vsc.retained_mtl_objs.clear();
    if (dd) {
        if (vsc.render_done_fence != VK_NULL_HANDLE && dd->destroy_fence) {
            dd->destroy_fence(dd->device, vsc.render_done_fence, nullptr);
            vsc.render_done_fence = VK_NULL_HANDLE;
        }
        for (VkFence f : vsc.slot_render_fences) {
            if (f != VK_NULL_HANDLE && dd->destroy_fence) {
                dd->destroy_fence(dd->device, f, nullptr);
            }
        }
        vsc.slot_render_fences.clear();
        for (uint32_t i = 0; i < VirtualSwapchain::kRingSize; ++i) {
            if (vsc.copy_fences[i] != VK_NULL_HANDLE && dd->destroy_fence) {
                dd->destroy_fence(dd->device, vsc.copy_fences[i], nullptr);
                vsc.copy_fences[i] = VK_NULL_HANDLE;
            }
            if (vsc.real_acquire_sems[i] != VK_NULL_HANDLE && dd->destroy_semaphore) {
                dd->destroy_semaphore(dd->device, vsc.real_acquire_sems[i], nullptr);
                vsc.real_acquire_sems[i] = VK_NULL_HANDLE;
            }
            if (vsc.real_present_sems[i] != VK_NULL_HANDLE && dd->destroy_semaphore) {
                dd->destroy_semaphore(dd->device, vsc.real_present_sems[i], nullptr);
                vsc.real_present_sems[i] = VK_NULL_HANDLE;
            }
        }
        if (vsc.copy_pool != VK_NULL_HANDLE && dd->destroy_command_pool) {
            dd->destroy_command_pool(dd->device, vsc.copy_pool, nullptr);
            vsc.copy_pool = VK_NULL_HANDLE;
        }
        if (vsc.upscaled_image != VK_NULL_HANDLE && dd->destroy_image) {
            dd->destroy_image(dd->device, vsc.upscaled_image, nullptr);
            vsc.upscaled_image = VK_NULL_HANDLE;
        }
        if (vsc.upscaled_memory != VK_NULL_HANDLE && dd->free_memory) {
            dd->free_memory(dd->device, vsc.upscaled_memory, nullptr);
            vsc.upscaled_memory = VK_NULL_HANDLE;
        }
        for (VkImage img : vsc.images) {
            if (img != VK_NULL_HANDLE && dd->destroy_image) {
                dd->destroy_image(dd->device, img, nullptr);
            }
        }
        for (VkDeviceMemory mem : vsc.memories) {
            if (mem != VK_NULL_HANDLE && dd->free_memory) {
                dd->free_memory(dd->device, mem, nullptr);
            }
        }
        if (vsc.real_swapchain != VK_NULL_HANDLE && dd->destroy_swapchain) {
            dd->destroy_swapchain(dd->device, vsc.real_swapchain, nullptr);
            vsc.real_swapchain = VK_NULL_HANDLE;
        }
    }
    vsc.images.clear();
    vsc.memories.clear();
    vsc.real_images.clear();
}

bool create_exported_vk_image(DeviceDispatch* dd,
                              VkDevice device,
                              VkFormat format,
                              uint32_t w,
                              uint32_t h,
                              uint32_t array_layers,
                              VkImageUsageFlags usage,
                              VkSharingMode sharing_mode,
                              uint32_t qf_count,
                              const uint32_t* qf_indices,
                              VkImage* out_img,
                              VkDeviceMemory* out_mem,
                              void** out_mtl_tex,
                              bool* out_retained) {
    if (out_retained) *out_retained = false;
    VkExportMetalObjectCreateInfoEXT exp_tex{};
    VkExternalMemoryImageCreateInfo ext_mem_img{};
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    if (dd->has_metal_objects) {
        exp_tex.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT;
        exp_tex.exportObjectType = VK_EXPORT_METAL_OBJECT_TYPE_METAL_TEXTURE_BIT_EXT;
        ici.pNext = &exp_tex;
    } else if (dd->has_ext_mem_metal) {
        ext_mem_img.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
        ext_mem_img.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_MTLHEAP_BIT_EXT;
        ici.pNext = &ext_mem_img;
    }
    ici.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {w, h, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = array_layers ? array_layers : 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = sharing_mode;
    ici.queueFamilyIndexCount = qf_count;
    ici.pQueueFamilyIndices = qf_indices;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage img = VK_NULL_HANDLE;
    if (dd->create_image(device, &ici, nullptr, &img) != VK_SUCCESS || img == VK_NULL_HANDLE) {
        return false;
    }

    VkMemoryRequirements req{};
    dd->get_image_memory_requirements(device, img, &req);
    VkMemoryDedicatedAllocateInfo ded_ai{};
    VkExportMemoryAllocateInfo exp_mem_ai{};
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = find_device_local_mem_type(dd, req.memoryTypeBits);
    if (dd->has_ext_mem_metal) {
        ded_ai.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        ded_ai.image = img;
        exp_mem_ai.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
        exp_mem_ai.pNext = &ded_ai;
        exp_mem_ai.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_MTLHEAP_BIT_EXT;
        mai.pNext = &exp_mem_ai;
    }
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (dd->allocate_memory(device, &mai, nullptr, &mem) != VK_SUCCESS || mem == VK_NULL_HANDLE) {
        dd->destroy_image(device, img, nullptr);
        return false;
    }

    if (dd->bind_image_memory(device, img, mem, 0) != VK_SUCCESS) {
        dd->destroy_image(device, img, nullptr);
        dd->free_memory(device, mem, nullptr);
        return false;
    }

    void* mtl_tex = nullptr;
    if (dd->has_metal_objects && dd->export_metal_objects) {
        VkExportMetalTextureInfoEXT tinfo{};
        tinfo.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_TEXTURE_INFO_EXT;
        tinfo.image = img;
        tinfo.plane = VK_IMAGE_ASPECT_COLOR_BIT;
        VkExportMetalObjectsInfoEXT objs{};
        objs.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
        objs.pNext = &tinfo;
        dd->export_metal_objects(device, &objs);
        mtl_tex = tinfo.mtlTexture;
    } else if (dd->has_ext_mem_metal && dd->get_memory_metal_handle) {
        VkMemoryGetMetalHandleInfoEXT gmhi{};
        gmhi.sType = VK_STRUCTURE_TYPE_MEMORY_GET_METAL_HANDLE_INFO_EXT;
        gmhi.memory = mem;
        gmhi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_MTLHEAP_BIT_EXT;
        void* heap_handle = nullptr;
        if (dd->get_memory_metal_handle(device, &gmhi, &heap_handle) == VK_SUCCESS && heap_handle) {
            mtl_tex = detroit_metalfx_texture_from_heap(heap_handle, w, h, format);
            if (mtl_tex && out_retained) *out_retained = true;
        }
    }
    if (!mtl_tex) {
        dd->destroy_image(device, img, nullptr);
        dd->free_memory(device, mem, nullptr);
        return false;
    }

    *out_img = img;
    *out_mem = mem;
    *out_mtl_tex = mtl_tex;
    return true;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkCreateSwapchainKHR(
    VkDevice device,
    const VkSwapchainCreateInfoKHR* pCreateInfo,
    const VkAllocationCallbacks* pAllocator,
    VkSwapchainKHR* pSwapchain) {
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->create_swapchain) return VK_ERROR_INITIALIZATION_FAILED;
    auto& st = state();

    VkSwapchainKHR old_real_swapchain = VK_NULL_HANDLE;
    bool old_is_virtual = false;
    if (pCreateInfo && pCreateInfo->oldSwapchain != VK_NULL_HANDLE) {
        std::lock_guard<std::mutex> lk(st.mfx_mutex);
        auto it = st.virtual_swapchains.find(pCreateInfo->oldSwapchain);
        if (it != st.virtual_swapchains.end() && it->second) {
            old_is_virtual = true;
            old_real_swapchain = it->second->real_swapchain;
        }
    }

    // Attempt MetalFX Spatial proxy backed by a REAL MoltenVK or KosmicKrisp swapchain
    const bool mfx_backend_ready =
        (dd->has_metal_objects && dd->export_metal_objects) ||
        (dd->has_ext_mem_metal && dd->get_memory_metal_handle && dd->standalone_mtl_queue);
    if (st.opt_metalfx_scale > 0.0f && pCreateInfo && pSwapchain &&
        mfx_backend_ready && dd->mtl_device &&
        dd->create_image && dd->allocate_memory && dd->bind_image_memory &&
        dd->get_image_memory_requirements && dd->create_command_pool &&
        dd->allocate_command_buffers && dd->begin_command_buffer && dd->end_command_buffer &&
        dd->cmd_pipeline_barrier && dd->cmd_copy_image && dd->cmd_blit_image &&
        dd->create_semaphore && dd->create_fence && dd->reset_fences &&
        dd->wait_for_fences && dd->get_swapchain_images && dd->acquire_next_image &&
        detroit_metalfx_has_surface(pCreateInfo->surface)) {
        uint32_t render_w = pCreateInfo->imageExtent.width;
        uint32_t render_h = pCreateInfo->imageExtent.height;
        uint32_t target_w = 0, target_h = 0;
        if (st.opt_metalfx_retina) {
            // Always derive Retina target from logical layer bounds in points (prevents 2x->4x->8x blowup on recreate!)
            uint32_t log_w = 0, log_h = 0;
            if (detroit_metalfx_get_logical_bounds(pCreateInfo->surface, &log_w, &log_h)) {
                target_w = align2_u32(static_cast<uint32_t>(std::lround(static_cast<double>(log_w) * st.opt_metalfx_out_scale)));
                target_h = align2_u32(static_cast<uint32_t>(std::lround(static_cast<double>(log_h) * st.opt_metalfx_out_scale)));
            } else {
                target_w = align2_u32(static_cast<uint32_t>(std::lround(static_cast<double>(render_w) * st.opt_metalfx_out_scale)));
                target_h = align2_u32(static_cast<uint32_t>(std::lround(static_cast<double>(render_h) * st.opt_metalfx_out_scale)));
            }
            detroit_metalfx_prepare_layer_scale(pCreateInfo->surface, target_w, target_h);
        } else {
            {
                std::lock_guard<std::mutex> lk(st.mfx_mutex);
                auto it = st.surface_native_extents.find(pCreateInfo->surface);
                if (it != st.surface_native_extents.end()) {
                    target_w = it->second.first;
                    target_h = it->second.second;
                }
            }
            if (target_w == 0 || target_h == 0) {
                detroit_metalfx_get_surface_extent(pCreateInfo->surface, false, &target_w, &target_h);
            }
            if (target_w == 0 || target_h == 0) {
                target_w = render_w;
                target_h = render_h;
            }
        }

        // Query MoltenVK's real surface capabilities (clamp to maxImageExtent, don't overwrite Retina target)
        VkSurfaceCapabilitiesKHR real_caps{};
        uint32_t real_w = target_w;
        uint32_t real_h = target_h;
        VkImageUsageFlags real_supported_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (st.real_get_surface_caps &&
            st.real_get_surface_caps(dd->physical_device, pCreateInfo->surface, &real_caps) == VK_SUCCESS) {
            if (real_w == 0 || real_h == 0) {
                real_w = real_caps.currentExtent.width;
                real_h = real_caps.currentExtent.height;
            }
            if (real_caps.maxImageExtent.width > 0 && real_caps.maxImageExtent.height > 0) {
                real_w = std::clamp(real_w, real_caps.minImageExtent.width, real_caps.maxImageExtent.width);
                real_h = std::clamp(real_h, real_caps.minImageExtent.height, real_caps.maxImageExtent.height);
            }
            real_supported_usage = real_caps.supportedUsageFlags;
        }
        // MTLFXSpatialScaler supports up to 3x in each dimension
        uint32_t out_w = std::min<uint32_t>(real_w, render_w * 3);
        uint32_t out_h = std::min<uint32_t>(real_h, render_h * 3);

        const bool format_ok = (pCreateInfo->imageFormat == VK_FORMAT_B8G8R8A8_UNORM ||
                                pCreateInfo->imageFormat == VK_FORMAT_B8G8R8A8_SRGB);

        if (format_ok && render_w >= 256 && render_h >= 256 &&
            out_w >= 800 && out_h >= 450 &&
            (out_w > render_w || out_h > render_h)) {
            uint32_t img_count = std::max<uint32_t>(3u, pCreateInfo->minImageCount);
            auto vsc = std::make_unique<VirtualSwapchain>();
            vsc->device = device;
            vsc->surface = pCreateInfo->surface;
            vsc->render_w = render_w;
            vsc->render_h = render_h;
            vsc->out_w = out_w;
            vsc->out_h = out_h;
            vsc->real_w = real_w;
            vsc->real_h = real_h;
            vsc->direct_present = dd->has_ext_mem_metal;

            bool ok = true;

            if (vsc->direct_present) {
                // Direct-to-CAMetalLayer path (KosmicKrisp / Metal 4):
                // No real_swapchain, no upscaled_image, no Vulkan copy_cmds — zero extra 3K copies!
                std::vector<void*> src_mtl_textures;
                src_mtl_textures.reserve(img_count);
                for (uint32_t i = 0; ok && i < img_count; ++i) {
                    VkImage img = VK_NULL_HANDLE;
                    VkDeviceMemory mem = VK_NULL_HANDLE;
                    void* mtl_tex = nullptr;
                    bool retained = false;
                    VkImageUsageFlags src_usage = pCreateInfo->imageUsage |
                                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                                  VK_IMAGE_USAGE_SAMPLED_BIT |
                                                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                    if (!create_exported_vk_image(dd, device, pCreateInfo->imageFormat,
                                                  render_w, render_h, pCreateInfo->imageArrayLayers,
                                                  src_usage, pCreateInfo->imageSharingMode,
                                                  pCreateInfo->queueFamilyIndexCount, pCreateInfo->pQueueFamilyIndices,
                                                  &img, &mem, &mtl_tex, &retained)) {
                        ok = false;
                        break;
                    }
                    VkFence rf = VK_NULL_HANDLE;
                    VkFenceCreateInfo rfci{};
                    rfci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
                    if (dd->create_fence(device, &rfci, nullptr, &rf) != VK_SUCCESS) {
                        ok = false;
                        break;
                    }
                    vsc->images.push_back(img);
                    vsc->memories.push_back(mem);
                    vsc->slot_render_fences.push_back(rf);
                    src_mtl_textures.push_back(mtl_tex);
                    if (retained) vsc->retained_mtl_objs.push_back(mtl_tex);
                }

                if (ok) {
                    vsc->mfx = detroit_metalfx_create_direct_scaler(
                        dd->mtl_device,
                        pCreateInfo->surface,
                        render_w, render_h,
                        out_w, out_h,
                        pCreateInfo->imageFormat,
                        pCreateInfo->presentMode,
                        img_count,
                        src_mtl_textures.data());
                    if (vsc->mfx) {
                        VkSwapchainKHR fake_handle = reinterpret_cast<VkSwapchainKHR>(vsc.get());
                        {
                            std::lock_guard<std::mutex> lk(st.mfx_mutex);
                            st.virtual_swapchains[fake_handle] = std::move(vsc);
                        }
                        *pSwapchain = fake_handle;
                        st.swapchains_created.fetch_add(1, std::memory_order_relaxed);
                        st.last_swapchain_w.store(out_w, std::memory_order_relaxed);
                        st.last_swapchain_h.store(out_h, std::memory_order_relaxed);
                        std::fprintf(stderr,
                                     "[detroit-vk-proxy] vkCreateSwapchainKHR [MetalFX DIRECT ASYNC] render=%ux%u -> mfx=%ux%u format=%d colorSpace=%d presentMode=%d images=%u\n",
                                     render_w, render_h, out_w, out_h,
                                     static_cast<int>(pCreateInfo->imageFormat),
                                     static_cast<int>(pCreateInfo->imageColorSpace),
                                     static_cast<int>(pCreateInfo->presentMode),
                                     img_count);
                        return VK_SUCCESS;
                    }
                }
                destroy_virtual_swapchain_resources(dd, *vsc);
                std::fprintf(stderr, "[detroit-metalfx] Direct async setup failed for %ux%u; falling back\n", render_w, render_h);
            } else {

            // 1. Create REAL MoltenVK swapchain at real_w x real_h
            VkSwapchainCreateInfoKHR real_ci = *pCreateInfo;
            real_ci.imageExtent = {real_w, real_h};
            real_ci.imageUsage = (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) & real_supported_usage;
            if (real_ci.imageUsage == 0) real_ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            real_ci.oldSwapchain = old_is_virtual ? old_real_swapchain : pCreateInfo->oldSwapchain;
            if (dd->create_swapchain(device, &real_ci, pAllocator, &vsc->real_swapchain) != VK_SUCCESS ||
                vsc->real_swapchain == VK_NULL_HANDLE) {
                ok = false;
            }

            if (ok) {
                uint32_t rcount = 0;
                if (dd->get_swapchain_images(device, vsc->real_swapchain, &rcount, nullptr) != VK_SUCCESS || rcount == 0) {
                    ok = false;
                } else {
                    vsc->real_images.resize(rcount);
                    if (dd->get_swapchain_images(device, vsc->real_swapchain, &rcount, vsc->real_images.data()) != VK_SUCCESS) {
                        ok = false;
                    }
                }
            }

            // 2. Create offscreen render-resolution VkImages (handed to Detroit) + export MTLTextures
            std::vector<void*> src_mtl_textures;
            src_mtl_textures.reserve(img_count);
            for (uint32_t i = 0; ok && i < img_count; ++i) {
                VkImage img = VK_NULL_HANDLE;
                VkDeviceMemory mem = VK_NULL_HANDLE;
                void* mtl_tex = nullptr;
                bool retained = false;
                VkImageUsageFlags src_usage = pCreateInfo->imageUsage |
                                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                              VK_IMAGE_USAGE_SAMPLED_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                if (!create_exported_vk_image(dd, device, pCreateInfo->imageFormat,
                                              render_w, render_h, pCreateInfo->imageArrayLayers,
                                              src_usage, pCreateInfo->imageSharingMode,
                                              pCreateInfo->queueFamilyIndexCount, pCreateInfo->pQueueFamilyIndices,
                                              &img, &mem, &mtl_tex, &retained)) {
                    ok = false;
                    break;
                }
                vsc->images.push_back(img);
                vsc->memories.push_back(mem);
                src_mtl_textures.push_back(mtl_tex);
                if (retained) vsc->retained_mtl_objs.push_back(mtl_tex);
            }

            // 3. Create Private upscaled VkImage at out_w x out_h (MetalFX writes directly here!)
            void* dst_mtl_tex = nullptr;
            if (ok) {
                bool dst_retained = false;
                VkImageUsageFlags up_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                             VK_IMAGE_USAGE_SAMPLED_BIT |
                                             VK_IMAGE_USAGE_STORAGE_BIT |
                                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                             VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                if (!create_exported_vk_image(dd, device, pCreateInfo->imageFormat,
                                              out_w, out_h, 1, up_usage,
                                              VK_SHARING_MODE_EXCLUSIVE, 0, nullptr,
                                              &vsc->upscaled_image, &vsc->upscaled_memory, &dst_mtl_tex, &dst_retained)) {
                    ok = false;
                } else if (dst_retained) {
                    vsc->retained_mtl_objs.push_back(dst_mtl_tex);
                }
            }

            // 4. Create copy command pool, 3 command buffers, fences, semaphores
            if (ok) {
                VkCommandPoolCreateInfo cpci{};
                cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
                cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
                cpci.queueFamilyIndex = dd->graphics_queue_family;
                if (dd->create_command_pool(device, &cpci, nullptr, &vsc->copy_pool) != VK_SUCCESS) {
                    ok = false;
                }
            }
            if (ok) {
                VkCommandBufferAllocateInfo cbai{};
                cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
                cbai.commandPool = vsc->copy_pool;
                cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                cbai.commandBufferCount = VirtualSwapchain::kRingSize;
                if (dd->allocate_command_buffers(device, &cbai, vsc->copy_cmds) != VK_SUCCESS) {
                    ok = false;
                }
            }
            for (uint32_t i = 0; ok && i < VirtualSwapchain::kRingSize; ++i) {
                VkFenceCreateInfo fci{};
                fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
                fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
                VkSemaphoreCreateInfo sci{};
                sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
                if (dd->create_fence(device, &fci, nullptr, &vsc->copy_fences[i]) != VK_SUCCESS ||
                    dd->create_semaphore(device, &sci, nullptr, &vsc->real_acquire_sems[i]) != VK_SUCCESS ||
                    dd->create_semaphore(device, &sci, nullptr, &vsc->real_present_sems[i]) != VK_SUCCESS) {
                    ok = false;
                    break;
                }
            }
            if (ok && dd->has_ext_mem_metal) {
                VkFenceCreateInfo rfci{};
                rfci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
                if (dd->create_fence(device, &rfci, nullptr, &vsc->render_done_fence) != VK_SUCCESS) {
                    ok = false;
                }
            }

            // 5. Create MTLFXSpatialScaler targeting upscaled_image's Private MTLTexture
            if (ok) {
                vsc->mfx = detroit_metalfx_create_scaler(
                    dd->mtl_device,
                    render_w, render_h,
                    out_w, out_h,
                    pCreateInfo->imageFormat,
                    img_count,
                    src_mtl_textures.data(),
                    dst_mtl_tex);
                if (vsc->mfx) {
                    VkSwapchainKHR fake_handle = reinterpret_cast<VkSwapchainKHR>(vsc.get());
                    {
                        std::lock_guard<std::mutex> lk(st.mfx_mutex);
                        st.virtual_swapchains[fake_handle] = std::move(vsc);
                    }
                    *pSwapchain = fake_handle;
                    st.swapchains_created.fetch_add(1, std::memory_order_relaxed);
                    st.last_swapchain_w.store(real_w, std::memory_order_relaxed);
                    st.last_swapchain_h.store(real_h, std::memory_order_relaxed);
                    std::fprintf(stderr,
                                 "[detroit-vk-proxy] vkCreateSwapchainKHR [MetalFX] render=%ux%u -> mfx=%ux%u -> real=%ux%u format=%d colorSpace=%d presentMode=%d images=%u\n",
                                 render_w, render_h, out_w, out_h, real_w, real_h,
                                 static_cast<int>(pCreateInfo->imageFormat),
                                 static_cast<int>(pCreateInfo->imageColorSpace),
                                 static_cast<int>(pCreateInfo->presentMode),
                                 img_count);
                    return VK_SUCCESS;
                }
            }
            destroy_virtual_swapchain_resources(dd, *vsc);
            std::fprintf(stderr, "[detroit-metalfx] Falling back to native swapchain for %ux%u (real_caps=%ux%u)\n",
                         render_w, render_h, real_w, real_h);
            }  // else (!direct_present)
        }
    }

    VkSwapchainCreateInfoKHR fallback_ci{};
    const VkSwapchainCreateInfoKHR* ci_use = pCreateInfo;
    if (old_is_virtual && pCreateInfo) {
        fallback_ci = *pCreateInfo;
        fallback_ci.oldSwapchain = old_real_swapchain;
        ci_use = &fallback_ci;
    }

    flush_pending_submits(VK_NULL_HANDLE);
    VkResult res = dd->create_swapchain(device, ci_use, pAllocator, pSwapchain);
    if (res == VK_SUCCESS && pCreateInfo) {
        st.swapchains_created.fetch_add(1, std::memory_order_relaxed);
        st.last_swapchain_w.store(pCreateInfo->imageExtent.width, std::memory_order_relaxed);
        st.last_swapchain_h.store(pCreateInfo->imageExtent.height, std::memory_order_relaxed);
        std::fprintf(stderr,
                     "[detroit-vk-proxy] vkCreateSwapchainKHR %ux%u format=%d colorSpace=%d presentMode=%d images=%u\n",
                     pCreateInfo->imageExtent.width,
                     pCreateInfo->imageExtent.height,
                     static_cast<int>(pCreateInfo->imageFormat),
                     static_cast<int>(pCreateInfo->imageColorSpace),
                     static_cast<int>(pCreateInfo->presentMode),
                     pCreateInfo->minImageCount);
    }
    return res;
}

VKAPI_ATTR void VKAPI_CALL proxy_vkDestroySwapchainKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    const VkAllocationCallbacks* pAllocator) {
    auto* dd = get_device_dispatch(device);
    auto& st = state();
    std::unique_ptr<VirtualSwapchain> vsc;
    {
        std::lock_guard<std::mutex> lk(st.mfx_mutex);
        auto it = st.virtual_swapchains.find(swapchain);
        if (it != st.virtual_swapchains.end()) {
            vsc = std::move(it->second);
            st.virtual_swapchains.erase(it);
        }
    }
    if (vsc) {
        flush_pending_submits(VK_NULL_HANDLE);
        if (dd && dd->device_wait_idle) dd->device_wait_idle(device);
        destroy_virtual_swapchain_resources(dd, *vsc);
        return;
    }
    flush_pending_submits(VK_NULL_HANDLE);
    if (dd && dd->destroy_swapchain) dd->destroy_swapchain(device, swapchain, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkGetSwapchainImagesKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    uint32_t* pSwapchainImageCount,
    VkImage* pSwapchainImages) {
    auto& st = state();
    {
        std::lock_guard<std::mutex> lk(st.mfx_mutex);
        auto it = st.virtual_swapchains.find(swapchain);
        if (it != st.virtual_swapchains.end() && it->second) {
            const auto& imgs = it->second->images;
            if (!pSwapchainImages) {
                if (pSwapchainImageCount) *pSwapchainImageCount = static_cast<uint32_t>(imgs.size());
                return VK_SUCCESS;
            }
            uint32_t to_copy = std::min<uint32_t>(*pSwapchainImageCount, static_cast<uint32_t>(imgs.size()));
            std::memcpy(pSwapchainImages, imgs.data(), to_copy * sizeof(VkImage));
            *pSwapchainImageCount = to_copy;
            return (to_copy < imgs.size()) ? VK_INCOMPLETE : VK_SUCCESS;
        }
    }
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->get_swapchain_images) return VK_ERROR_INITIALIZATION_FAILED;
    return dd->get_swapchain_images(device, swapchain, pSwapchainImageCount, pSwapchainImages);
}

VkResult virtual_acquire_image(VkDevice device,
                               VkSwapchainKHR swapchain,
                               VkSemaphore semaphore,
                               VkFence fence,
                               uint32_t* pImageIndex,
                               bool* handled) {
    auto& st = state();
    VirtualSwapchain* vsc = nullptr;
    {
        std::lock_guard<std::mutex> lk(st.mfx_mutex);
        auto it = st.virtual_swapchains.find(swapchain);
        if (it != st.virtual_swapchains.end() && it->second) {
            vsc = it->second.get();
        }
    }
    if (!vsc || !vsc->mfx) {
        *handled = false;
        return VK_SUCCESS;
    }
    *handled = true;

    // Pace CPU input/render loop tightly to GPU completion (max kRingSize=2 frames in flight)
    // to prevent GPU queue buildup and macOS WindowServer input lag.
    auto* dd = get_device_dispatch(device);
    if (dd && dd->wait_for_fences) {
        const uint32_t r = vsc->ring_idx % VirtualSwapchain::kRingSize;
        if (vsc->copy_fences[r] != VK_NULL_HANDLE) {
            dd->wait_for_fences(vsc->device, 1, &vsc->copy_fences[r], VK_TRUE, 2000000000ULL);
        }
    }

    uint32_t idx = detroit_metalfx_acquire_slot(vsc->mfx);
    if (pImageIndex) *pImageIndex = idx;

    if (dd && dd->queue_submit && dd->primary_queue != VK_NULL_HANDLE &&
        (semaphore != VK_NULL_HANDLE || fence != VK_NULL_HANDLE)) {
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        if (semaphore != VK_NULL_HANDLE) {
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &semaphore;
        }
        dd->queue_submit(dd->primary_queue, 1, &si, fence);
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkAcquireNextImageKHR(
    VkDevice device,
    VkSwapchainKHR swapchain,
    uint64_t timeout,
    VkSemaphore semaphore,
    VkFence fence,
    uint32_t* pImageIndex) {
    bool handled = false;
    VkResult vres = virtual_acquire_image(device, swapchain, semaphore, fence, pImageIndex, &handled);
    if (handled) return vres;
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->acquire_next_image) return VK_ERROR_INITIALIZATION_FAILED;
    return dd->acquire_next_image(device, swapchain, timeout, semaphore, fence, pImageIndex);
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkAcquireNextImage2KHR(
    VkDevice device,
    const VkAcquireNextImageInfoKHR* pAcquireInfo,
    uint32_t* pImageIndex) {
    if (pAcquireInfo) {
        bool handled = false;
        VkResult vres = virtual_acquire_image(
            device, pAcquireInfo->swapchain, pAcquireInfo->semaphore, pAcquireInfo->fence, pImageIndex, &handled);
        if (handled) return vres;
    }
    auto* dd = get_device_dispatch(device);
    if (!dd || !dd->acquire_next_image2) return VK_ERROR_INITIALIZATION_FAILED;
    return dd->acquire_next_image2(device, pAcquireInfo, pImageIndex);
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkQueueSubmit(
    VkQueue queue,
    uint32_t submitCount,
    const VkSubmitInfo* pSubmits,
    VkFence fence) {
    auto* dd = get_device_dispatch(VK_NULL_HANDLE);
    if (!dd || !dd->queue_submit) return VK_ERROR_INITIALIZATION_FAILED;
    auto& st = state();

    st.frame_submits.fetch_add(1, std::memory_order_relaxed);
    st.total_submits.fetch_add(1, std::memory_order_relaxed);

    uint64_t cb_count = 0;
    bool has_sem = false;
    bool has_pnext = false;
    for (uint32_t i = 0; i < submitCount && pSubmits; ++i) {
        cb_count += pSubmits[i].commandBufferCount;
        if (pSubmits[i].waitSemaphoreCount > 0 || pSubmits[i].signalSemaphoreCount > 0) {
            has_sem = true;
        }
        if (pSubmits[i].pNext != nullptr) {
            has_pnext = true;
        }
    }
    st.total_cmd_buffers.fetch_add(cb_count, std::memory_order_relaxed);

    if (fence != VK_NULL_HANDLE) st.submits_with_fence.fetch_add(1, std::memory_order_relaxed);
    if (has_sem) st.submits_with_sem.fetch_add(1, std::memory_order_relaxed);
    if (fence == VK_NULL_HANDLE && !has_sem) st.submits_fenceless_semless.fetch_add(1, std::memory_order_relaxed);

    if (st.opt_submit_batch) {
        if (fence == VK_NULL_HANDLE && !has_sem && !has_pnext && submitCount > 0 && pSubmits) {
            std::lock_guard<std::mutex> lk(st.submit_mutex);
            auto& pend = st.pending_cmdbufs[queue];
            for (uint32_t i = 0; i < submitCount; ++i) {
                for (uint32_t j = 0; j < pSubmits[i].commandBufferCount; ++j) {
                    pend.push_back(pSubmits[i].pCommandBuffers[j]);
                }
            }
            st.submits_coalesced.fetch_add(1, std::memory_order_relaxed);
            return VK_SUCCESS;
        }

        // Non-batchable submit: if we have pending cmdbufs on this queue, merge or prepend them cleanly
        std::vector<VkCommandBuffer> pend;
        {
            std::lock_guard<std::mutex> lk(st.submit_mutex);
            auto it = st.pending_cmdbufs.find(queue);
            if (it != st.pending_cmdbufs.end() && !it->second.empty()) {
                pend = std::move(it->second);
                it->second.clear();
            }
        }
        if (!pend.empty()) {
            // Merge into a single vkQueueSubmit call by prepending one VkSubmitInfo
            std::vector<VkSubmitInfo> merged;
            merged.reserve(submitCount + 1);
            VkSubmitInfo pre{};
            pre.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            pre.commandBufferCount = static_cast<uint32_t>(pend.size());
            pre.pCommandBuffers = pend.data();
            merged.push_back(pre);
            for (uint32_t i = 0; i < submitCount; ++i) {
                merged.push_back(pSubmits[i]);
            }
            st.real_driver_submits.fetch_add(1, std::memory_order_relaxed);
            return dd->queue_submit(queue, static_cast<uint32_t>(merged.size()), merged.data(), fence);
        }
    }

    st.real_driver_submits.fetch_add(1, std::memory_order_relaxed);
    return dd->queue_submit(queue, submitCount, pSubmits, fence);
}

VKAPI_ATTR VkResult VKAPI_CALL proxy_vkQueuePresentKHR(
    VkQueue queue,
    const VkPresentInfoKHR* pPresentInfo) {
    flush_pending_submits(VK_NULL_HANDLE);
    auto* dd = get_device_dispatch(VK_NULL_HANDLE);
    if (!dd || !dd->queue_present) return VK_ERROR_INITIALIZATION_FAILED;
    auto& st = state();

    VkResult res = VK_SUCCESS;
    bool handled_virtual = false;
    if (pPresentInfo && pPresentInfo->swapchainCount > 0 && pPresentInfo->pSwapchains && pPresentInfo->pImageIndices) {
        VirtualSwapchain* vsc = nullptr;
        {
            std::lock_guard<std::mutex> lk(st.mfx_mutex);
            auto it = st.virtual_swapchains.find(pPresentInfo->pSwapchains[0]);
            if (it != st.virtual_swapchains.end() && it->second) {
                vsc = it->second.get();
            }
        }
        if (vsc && vsc->mfx && vsc->direct_present) {
            handled_virtual = true;
            uint32_t slot = pPresentInfo->pImageIndices[0];
            if (slot < vsc->slot_render_fences.size() && dd->queue_submit && dd->standalone_mtl_queue) {
                VkFence rf = vsc->slot_render_fences[slot];
                dd->reset_fences(vsc->device, 1, &rf);

                std::vector<VkPipelineStageFlags> stages(pPresentInfo->waitSemaphoreCount,
                                                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
                VkSubmitInfo wait_si{};
                wait_si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                if (pPresentInfo->waitSemaphoreCount > 0 && pPresentInfo->pWaitSemaphores) {
                    wait_si.waitSemaphoreCount = pPresentInfo->waitSemaphoreCount;
                    wait_si.pWaitSemaphores = pPresentInfo->pWaitSemaphores;
                    wait_si.pWaitDstStageMask = stages.data();
                }
                dd->queue_submit(queue, 1, &wait_si, rf);

                struct FenceWaitCtx {
                    DeviceDispatch* dd;
                    VkDevice device;
                    VkFence fence;
                };
                auto* ctx = new FenceWaitCtx{dd, vsc->device, rf};
                auto wait_cb = [](void* p) {
                    auto* c = static_cast<FenceWaitCtx*>(p);
                    if (c && c->dd && c->dd->wait_for_fences) {
                        c->dd->wait_for_fences(c->device, 1, &c->fence, VK_TRUE, 2000000000ULL);
                    }
                    delete c;
                };
                if (detroit_metalfx_present_direct_async(vsc->mfx, slot, dd->standalone_mtl_queue, wait_cb, ctx)) {
                    st.metalfx_frames.fetch_add(1, std::memory_order_relaxed);
                } else {
                    delete ctx;
                }
                if (pPresentInfo->pResults) pPresentInfo->pResults[0] = VK_SUCCESS;
                res = VK_SUCCESS;
            }
        } else if (vsc && vsc->mfx && vsc->real_swapchain != VK_NULL_HANDLE) {
            handled_virtual = true;
            // 1. Consume Detroit's wait semaphores on queue; for standalone Metal queue (KosmicKrisp),
            //    signal render_done_fence and wait so render writes to src[slot] finish before MetalFX reads it.
            const bool use_standalone = (dd->has_ext_mem_metal && dd->standalone_mtl_queue != nullptr);
            if (dd->queue_submit && (use_standalone || (pPresentInfo->waitSemaphoreCount > 0 && pPresentInfo->pWaitSemaphores))) {
                std::vector<VkPipelineStageFlags> stages(pPresentInfo->waitSemaphoreCount,
                                                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
                VkSubmitInfo wait_si{};
                wait_si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                if (pPresentInfo->waitSemaphoreCount > 0 && pPresentInfo->pWaitSemaphores) {
                    wait_si.waitSemaphoreCount = pPresentInfo->waitSemaphoreCount;
                    wait_si.pWaitSemaphores = pPresentInfo->pWaitSemaphores;
                    wait_si.pWaitDstStageMask = stages.data();
                }
                VkFence wait_fence = use_standalone ? vsc->render_done_fence : VK_NULL_HANDLE;
                dd->queue_submit(queue, 1, &wait_si, wait_fence);
                if (use_standalone && wait_fence != VK_NULL_HANDLE) {
                    dd->wait_for_fences(vsc->device, 1, &wait_fence, VK_TRUE, 2000000000ULL);
                    dd->reset_fences(vsc->device, 1, &wait_fence);
                }
            }

            // 2. Encode Apple MTLFXSpatialScaler (src[slot] -> upscaled_image)
            void* mtl_q = use_standalone ? dd->standalone_mtl_queue : get_or_export_mtl_queue(dd, queue);
            bool mfx_ok = detroit_metalfx_encode_upscale(vsc->mfx, pPresentInfo->pImageIndices[0], mtl_q, use_standalone);

            // 3. Acquire a REAL MoltenVK swapchain image, copy upscaled_image -> real_image, and call REAL dd->queue_present!
            const uint32_t r = (vsc->ring_idx++) % VirtualSwapchain::kRingSize;
            dd->wait_for_fences(vsc->device, 1, &vsc->copy_fences[r], VK_TRUE, 2000000000ULL);
            dd->reset_fences(vsc->device, 1, &vsc->copy_fences[r]);

            uint32_t real_idx = 0;
            VkResult acq_res = dd->acquire_next_image(
                vsc->device, vsc->real_swapchain, UINT64_MAX,
                vsc->real_acquire_sems[r], VK_NULL_HANDLE, &real_idx);

            if ((acq_res == VK_SUCCESS || acq_res == VK_SUBOPTIMAL_KHR) && real_idx < vsc->real_images.size()) {
                VkCommandBuffer cmd = vsc->copy_cmds[r];
                dd->reset_command_buffer(cmd, 0);
                VkCommandBufferBeginInfo bi{};
                bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                dd->begin_command_buffer(cmd, &bi);

                VkImageMemoryBarrier pre[2]{};
                pre[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                pre[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
                pre[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                pre[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                pre[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                pre[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre[0].image = vsc->upscaled_image;
                pre[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

                pre[1].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                pre[1].srcAccessMask = 0;
                pre[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                pre[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                pre[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                pre[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pre[1].image = vsc->real_images[real_idx];
                pre[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

                dd->cmd_pipeline_barrier(cmd,
                                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                                         0, 0, nullptr, 0, nullptr, 2, pre);

                if (vsc->out_w == vsc->real_w && vsc->out_h == vsc->real_h) {
                    VkImageCopy region{};
                    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    region.extent = {vsc->out_w, vsc->out_h, 1};
                    dd->cmd_copy_image(cmd,
                                       vsc->upscaled_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       vsc->real_images[real_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       1, &region);
                } else {
                    VkImageBlit blit{};
                    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    blit.srcOffsets[1] = {static_cast<int32_t>(vsc->out_w), static_cast<int32_t>(vsc->out_h), 1};
                    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                    blit.dstOffsets[1] = {static_cast<int32_t>(vsc->real_w), static_cast<int32_t>(vsc->real_h), 1};
                    dd->cmd_blit_image(cmd,
                                       vsc->upscaled_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       vsc->real_images[real_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                       1, &blit, VK_FILTER_LINEAR);
                }

                VkImageMemoryBarrier post{};
                post.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                post.dstAccessMask = 0;
                post.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                post.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                post.image = vsc->real_images[real_idx];
                post.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                dd->cmd_pipeline_barrier(cmd,
                                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                         0, 0, nullptr, 0, nullptr, 1, &post);

                dd->end_command_buffer(cmd);

                VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
                VkSubmitInfo copy_si{};
                copy_si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                copy_si.waitSemaphoreCount = 1;
                copy_si.pWaitSemaphores = &vsc->real_acquire_sems[r];
                copy_si.pWaitDstStageMask = &wait_stage;
                copy_si.commandBufferCount = 1;
                copy_si.pCommandBuffers = &cmd;
                copy_si.signalSemaphoreCount = 1;
                copy_si.pSignalSemaphores = &vsc->real_present_sems[r];
                dd->queue_submit(queue, 1, &copy_si, vsc->copy_fences[r]);

                VkPresentInfoKHR real_pi{};
                real_pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
                real_pi.waitSemaphoreCount = 1;
                real_pi.pWaitSemaphores = &vsc->real_present_sems[r];
                real_pi.swapchainCount = 1;
                real_pi.pSwapchains = &vsc->real_swapchain;
                real_pi.pImageIndices = &real_idx;
                res = dd->queue_present(queue, &real_pi);
                if (mfx_ok && (res == VK_SUCCESS || res == VK_SUBOPTIMAL_KHR)) {
                    st.metalfx_frames.fetch_add(1, std::memory_order_relaxed);
                }
            } else {
                res = (acq_res == VK_ERROR_OUT_OF_DATE_KHR) ? VK_ERROR_OUT_OF_DATE_KHR : VK_SUCCESS;
                // Re-signal fence so next ring wrap doesn't wait forever
                VkSubmitInfo empty_si{};
                empty_si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                dd->queue_submit(queue, 1, &empty_si, vsc->copy_fences[r]);
            }

            if (pPresentInfo->pResults) {
                for (uint32_t i = 0; i < pPresentInfo->swapchainCount; ++i) {
                    pPresentInfo->pResults[i] = res;
                }
            }
        }
    }

    if (!handled_virtual) {
        res = dd->queue_present(queue, pPresentInfo);
    }

    uint64_t t = now_ns();
    FrameRecord rec{};
    rec.timestamp_sec = static_cast<double>(t - st.start_ns) / 1e9;
    rec.submits = st.frame_submits.exchange(0, std::memory_order_relaxed);
    rec.draws = st.frame_draws.exchange(0, std::memory_order_relaxed);
    rec.dispatches = st.frame_dispatches.exchange(0, std::memory_order_relaxed);
    rec.pipeline_binds = st.frame_pipeline_binds.exchange(0, std::memory_order_relaxed);
    rec.desc_binds = st.frame_desc_binds.exchange(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(st.frame_mutex);
        if (st.last_present_ns != 0 && t > st.last_present_ns) {
            rec.frametime_ms = static_cast<double>(t - st.last_present_ns) / 1e6;
        } else {
            rec.frametime_ms = 0.0;
        }
        st.last_present_ns = t;
        st.frames.push_back(rec);
    }
    return res;
}

// Synchronization/reset flush boundaries for safe submit batching
VKAPI_ATTR VkResult VKAPI_CALL proxy_vkQueueWaitIdle(VkQueue queue) {
    flush_pending_submits(queue);
    return get_device_dispatch(VK_NULL_HANDLE)->queue_wait_idle(queue);
}
VKAPI_ATTR VkResult VKAPI_CALL proxy_vkDeviceWaitIdle(VkDevice device) {
    flush_pending_submits(VK_NULL_HANDLE);
    return get_device_dispatch(device)->device_wait_idle(device);
}
VKAPI_ATTR VkResult VKAPI_CALL proxy_vkWaitForFences(
    VkDevice device, uint32_t fenceCount, const VkFence* pFences, VkBool32 waitAll, uint64_t timeout) {
    flush_pending_submits(VK_NULL_HANDLE);
    return get_device_dispatch(device)->wait_for_fences(device, fenceCount, pFences, waitAll, timeout);
}
VKAPI_ATTR VkResult VKAPI_CALL proxy_vkGetFenceStatus(VkDevice device, VkFence fence) {
    flush_pending_submits(VK_NULL_HANDLE);
    return get_device_dispatch(device)->get_fence_status(device, fence);
}
VKAPI_ATTR VkResult VKAPI_CALL proxy_vkGetQueryPoolResults(
    VkDevice device, VkQueryPool qp, uint32_t fq, uint32_t qc, size_t ds, void* pData, VkDeviceSize stride, VkQueryResultFlags flags) {
    flush_pending_submits(VK_NULL_HANDLE);
    return get_device_dispatch(device)->get_query_pool_results(device, qp, fq, qc, ds, pData, stride, flags);
}
VKAPI_ATTR VkResult VKAPI_CALL proxy_vkResetCommandBuffer(VkCommandBuffer cmd, VkCommandBufferResetFlags flags) {
    flush_pending_submits(VK_NULL_HANDLE);
    return get_device_dispatch(VK_NULL_HANDLE)->reset_command_buffer(cmd, flags);
}
VKAPI_ATTR VkResult VKAPI_CALL proxy_vkResetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags) {
    flush_pending_submits(VK_NULL_HANDLE);
    return get_device_dispatch(device)->reset_command_pool(device, pool, flags);
}
VKAPI_ATTR void VKAPI_CALL proxy_vkFreeCommandBuffers(
    VkDevice device, VkCommandPool pool, uint32_t count, const VkCommandBuffer* pCmds) {
    flush_pending_submits(VK_NULL_HANDLE);
    get_device_dispatch(device)->free_command_buffers(device, pool, count, pCmds);
}
VKAPI_ATTR void VKAPI_CALL proxy_vkDestroyCommandPool(
    VkDevice device, VkCommandPool pool, const VkAllocationCallbacks* pAlloc) {
    flush_pending_submits(VK_NULL_HANDLE);
    get_device_dispatch(device)->destroy_command_pool(device, pool, pAlloc);
}

VKAPI_ATTR void VKAPI_CALL proxy_vkCmdDraw(
    VkCommandBuffer cmd, uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi) {
    auto& st = state();
    st.frame_draws.fetch_add(1, std::memory_order_relaxed);
    st.total_draws.fetch_add(1, std::memory_order_relaxed);
    get_device_dispatch(VK_NULL_HANDLE)->cmd_draw(cmd, vc, ic, fv, fi);
}

VKAPI_ATTR void VKAPI_CALL proxy_vkCmdDrawIndexed(
    VkCommandBuffer cmd, uint32_t idx, uint32_t ic, uint32_t fi, int32_t vo, uint32_t finst) {
    auto& st = state();
    st.frame_draws.fetch_add(1, std::memory_order_relaxed);
    st.total_draws.fetch_add(1, std::memory_order_relaxed);
    get_device_dispatch(VK_NULL_HANDLE)->cmd_draw_indexed(cmd, idx, ic, fi, vo, finst);
}

VKAPI_ATTR void VKAPI_CALL proxy_vkCmdDrawIndirect(
    VkCommandBuffer cmd, VkBuffer buf, VkDeviceSize off, uint32_t dc, uint32_t stride) {
    auto& st = state();
    st.frame_draws.fetch_add(dc, std::memory_order_relaxed);
    st.total_draws.fetch_add(dc, std::memory_order_relaxed);
    get_device_dispatch(VK_NULL_HANDLE)->cmd_draw_indirect(cmd, buf, off, dc, stride);
}

VKAPI_ATTR void VKAPI_CALL proxy_vkCmdDrawIndexedIndirect(
    VkCommandBuffer cmd, VkBuffer buf, VkDeviceSize off, uint32_t dc, uint32_t stride) {
    auto& st = state();
    st.frame_draws.fetch_add(dc, std::memory_order_relaxed);
    st.total_draws.fetch_add(dc, std::memory_order_relaxed);
    get_device_dispatch(VK_NULL_HANDLE)->cmd_draw_indexed_indirect(cmd, buf, off, dc, stride);
}

VKAPI_ATTR void VKAPI_CALL proxy_vkCmdDispatch(
    VkCommandBuffer cmd, uint32_t x, uint32_t y, uint32_t z) {
    auto& st = state();
    st.frame_dispatches.fetch_add(1, std::memory_order_relaxed);
    st.total_dispatches.fetch_add(1, std::memory_order_relaxed);
    get_device_dispatch(VK_NULL_HANDLE)->cmd_dispatch(cmd, x, y, z);
}

VKAPI_ATTR void VKAPI_CALL proxy_vkCmdBindPipeline(
    VkCommandBuffer cmd, VkPipelineBindPoint bp, VkPipeline pipe) {
    state().frame_pipeline_binds.fetch_add(1, std::memory_order_relaxed);
    get_device_dispatch(VK_NULL_HANDLE)->cmd_bind_pipeline(cmd, bp, pipe);
}

VKAPI_ATTR void VKAPI_CALL proxy_vkCmdBindDescriptorSets(
    VkCommandBuffer cmd, VkPipelineBindPoint bp, VkPipelineLayout layout,
    uint32_t firstSet, uint32_t dsCount, const VkDescriptorSet* pDS,
    uint32_t dynCount, const uint32_t* pDyn) {
    state().frame_desc_binds.fetch_add(1, std::memory_order_relaxed);
    get_device_dispatch(VK_NULL_HANDLE)->cmd_bind_descriptor_sets(
        cmd, bp, layout, firstSet, dsCount, pDS, dynCount, pDyn);
}

PFN_vkVoidFunction lookup_device_hook(const char* pName, PFN_vkVoidFunction real_fn) {
    if (!real_fn || !pName) return real_fn;
    auto& st = state();

    if (std::strcmp(pName, "vkDestroyDevice") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkDestroyDevice);
    if (std::strcmp(pName, "vkCreatePipelineCache") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreatePipelineCache);
    if (std::strcmp(pName, "vkGetPipelineCacheData") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkGetPipelineCacheData);
    if (std::strcmp(pName, "vkCreateShaderModule") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateShaderModule);
    if (std::strcmp(pName, "vkCreateGraphicsPipelines") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateGraphicsPipelines);
    if (std::strcmp(pName, "vkCreateComputePipelines") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateComputePipelines);
    if (std::strcmp(pName, "vkCreateDescriptorPool") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateDescriptorPool);
    if (std::strcmp(pName, "vkAllocateDescriptorSets") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkAllocateDescriptorSets);
    if (std::strcmp(pName, "vkQueueSubmit") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkQueueSubmit);
    if (std::strcmp(pName, "vkQueuePresentKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkQueuePresentKHR);
    if (std::strcmp(pName, "vkCreateSwapchainKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateSwapchainKHR);
    if (std::strcmp(pName, "vkDestroySwapchainKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkDestroySwapchainKHR);
    if (std::strcmp(pName, "vkGetSwapchainImagesKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkGetSwapchainImagesKHR);
    if (std::strcmp(pName, "vkAcquireNextImageKHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkAcquireNextImageKHR);
    if (std::strcmp(pName, "vkAcquireNextImage2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkAcquireNextImage2KHR);

    if (st.opt_sanitize_blend) {
        if (std::strcmp(pName, "vkCreateRenderPass") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateRenderPass);
        if (std::strcmp(pName, "vkCreateRenderPass2") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateRenderPass2);
        if (std::strcmp(pName, "vkCreateRenderPass2KHR") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateRenderPass2KHR);
        if (std::strcmp(pName, "vkDestroyRenderPass") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkDestroyRenderPass);
    }

    if (st.opt_submit_batch) {
        if (std::strcmp(pName, "vkQueueWaitIdle") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkQueueWaitIdle);
        if (std::strcmp(pName, "vkDeviceWaitIdle") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkDeviceWaitIdle);
        if (std::strcmp(pName, "vkWaitForFences") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkWaitForFences);
        if (std::strcmp(pName, "vkGetFenceStatus") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkGetFenceStatus);
        if (std::strcmp(pName, "vkGetQueryPoolResults") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkGetQueryPoolResults);
        if (std::strcmp(pName, "vkResetCommandBuffer") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkResetCommandBuffer);
        if (std::strcmp(pName, "vkResetCommandPool") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkResetCommandPool);
        if (std::strcmp(pName, "vkFreeCommandBuffers") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkFreeCommandBuffers);
        if (std::strcmp(pName, "vkDestroyCommandPool") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkDestroyCommandPool);
    }

    if (st.draw_stats_enabled) {
        if (std::strcmp(pName, "vkCmdDraw") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCmdDraw);
        if (std::strcmp(pName, "vkCmdDrawIndexed") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCmdDrawIndexed);
        if (std::strcmp(pName, "vkCmdDrawIndirect") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCmdDrawIndirect);
        if (std::strcmp(pName, "vkCmdDrawIndexedIndirect") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCmdDrawIndexedIndirect);
        if (std::strcmp(pName, "vkCmdDispatch") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCmdDispatch);
        if (std::strcmp(pName, "vkCmdBindPipeline") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCmdBindPipeline);
        if (std::strcmp(pName, "vkCmdBindDescriptorSets") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCmdBindDescriptorSets);
    }
    return real_fn;
}

}  // namespace

EXPORT_VK VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    auto& st = state();
    st.ensure_init();
    if (!pName) return nullptr;
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
    }
    auto* dd = get_device_dispatch(device);
    PFN_vkGetDeviceProcAddr real_gdpa = (dd && dd->get_device_proc_addr) ? dd->get_device_proc_addr : st.real_gdpa;
    if (!real_gdpa) return nullptr;
    PFN_vkVoidFunction real_fn = real_gdpa(device, pName);
    return lookup_device_hook(pName, real_fn);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkCreateMetalSurfaceEXT(VkInstance instance,
                        const VkMetalSurfaceCreateInfoEXT* pCreateInfo,
                        const VkAllocationCallbacks* pAllocator,
                        VkSurfaceKHR* pSurface);
EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkCreateMacOSSurfaceMVK(VkInstance instance,
                        const VkMacOSSurfaceCreateInfoMVK* pCreateInfo,
                        const VkAllocationCallbacks* pAllocator,
                        VkSurfaceKHR* pSurface);
EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkDestroySurfaceKHR(VkInstance instance,
                    VkSurfaceKHR surface,
                    const VkAllocationCallbacks* pAllocator);

EXPORT_VK VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    auto& st = state();
    st.ensure_init();
    if (!pName || !st.real_gipa) return nullptr;

    if (std::strcmp(pName, "vkGetInstanceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(vkGetInstanceProcAddr);
    if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr);
    if (std::strcmp(pName, "vkCreateInstance") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateInstance);
    if (std::strcmp(pName, "vkCreateMetalSurfaceEXT") == 0) {
        PFN_vkVoidFunction real_fn = st.real_gipa(instance, pName);
        if (real_fn) {
            st.real_create_metal_surface = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(vkCreateMetalSurfaceEXT);
        }
        return nullptr;
    }
    if (std::strcmp(pName, "vkCreateMacOSSurfaceMVK") == 0) {
        PFN_vkVoidFunction real_fn = st.real_gipa(instance, pName);
        if (real_fn) {
            st.real_create_macos_surface = reinterpret_cast<PFN_vkCreateMacOSSurfaceMVK>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(vkCreateMacOSSurfaceMVK);
        }
        return nullptr;
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0) {
        PFN_vkVoidFunction real_fn = st.real_gipa(instance, pName);
        if (real_fn) {
            st.real_get_surface_caps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
        }
        return nullptr;
    }
    if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceCapabilities2KHR") == 0) {
        PFN_vkVoidFunction real_fn = st.real_gipa(instance, pName);
        if (real_fn) {
            st.real_get_surface_caps2 = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkGetPhysicalDeviceSurfaceCapabilities2KHR);
        }
        return nullptr;
    }

    PFN_vkVoidFunction real_fn = st.real_gipa(instance, pName);
    if (!real_fn) return nullptr;

    if (instance != VK_NULL_HANDLE) {
        if (std::strcmp(pName, "vkDestroyInstance") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkDestroyInstance);
        if (std::strcmp(pName, "vkCreateDevice") == 0)
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkCreateDevice);
        if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceFormatsKHR") == 0) {
            st.real_get_surface_formats = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkGetPhysicalDeviceSurfaceFormatsKHR);
        }
        if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceFormats2KHR") == 0) {
            st.real_get_surface_formats2 = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceFormats2KHR>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkGetPhysicalDeviceSurfaceFormats2KHR);
        }
        if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0) {
            st.real_get_surface_caps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
        }
        if (std::strcmp(pName, "vkGetPhysicalDeviceSurfaceCapabilities2KHR") == 0) {
            st.real_get_surface_caps2 = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(proxy_vkGetPhysicalDeviceSurfaceCapabilities2KHR);
        }
        if (std::strcmp(pName, "vkCreateMetalSurfaceEXT") == 0) {
            st.real_create_metal_surface = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(vkCreateMetalSurfaceEXT);
        }
        if (std::strcmp(pName, "vkCreateMacOSSurfaceMVK") == 0) {
            st.real_create_macos_surface = reinterpret_cast<PFN_vkCreateMacOSSurfaceMVK>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(vkCreateMacOSSurfaceMVK);
        }
        if (std::strcmp(pName, "vkDestroySurfaceKHR") == 0) {
            st.real_destroy_surface = reinterpret_cast<PFN_vkDestroySurfaceKHR>(real_fn);
            return reinterpret_cast<PFN_vkVoidFunction>(vkDestroySurfaceKHR);
        }
        return lookup_device_hook(pName, real_fn);
    }
    return real_fn;
}

// Direct exported symbols that Wine's win32u.so / winemac.so resolve via dlsym()

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkCreateInstance(const VkInstanceCreateInfo* pCreateInfo,
                 const VkAllocationCallbacks* pAllocator,
                 VkInstance* pInstance) {
    return proxy_vkCreateInstance(pCreateInfo, pAllocator, pInstance);
}

EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks* pAllocator) {
    proxy_vkDestroyInstance(instance, pAllocator);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceExtensionProperties(const char* pLayerName,
                                       uint32_t* pPropertyCount,
                                       VkExtensionProperties* pProperties) {
    auto& st = state();
    st.ensure_init();
    auto fn = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        st.real_gipa ? st.real_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties") : nullptr);
    return fn ? fn(pLayerName, pPropertyCount, pProperties) : VK_ERROR_INITIALIZATION_FAILED;
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceLayerProperties(uint32_t* pPropertyCount,
                                   VkLayerProperties* pProperties) {
    auto& st = state();
    st.ensure_init();
    auto fn = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(
        st.real_gipa ? st.real_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties") : nullptr);
    return fn ? fn(pPropertyCount, pProperties) : VK_ERROR_INITIALIZATION_FAILED;
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkEnumerateInstanceVersion(uint32_t* pApiVersion) {
    auto& st = state();
    st.ensure_init();
    auto fn = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        st.real_gipa ? st.real_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion") : nullptr);
    return fn ? fn(pApiVersion) : VK_ERROR_INITIALIZATION_FAILED;
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkEnumeratePhysicalDevices(VkInstance instance,
                           uint32_t* pPhysicalDeviceCount,
                           VkPhysicalDevice* pPhysicalDevices) {
    auto& st = state();
    st.ensure_init();
    auto fn = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        st.real_gipa ? st.real_gipa(instance, "vkEnumeratePhysicalDevices") : nullptr);
    return fn ? fn(instance, pPhysicalDeviceCount, pPhysicalDevices) : VK_ERROR_INITIALIZATION_FAILED;
}

EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice physicalDevice,
                                    VkPhysicalDeviceMemoryProperties* pMemoryProperties) {
    auto& st = state();
    st.ensure_init();
    auto fn = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        st.icd_handle ? dlsym(st.icd_handle, "vkGetPhysicalDeviceMemoryProperties") : nullptr);
    if (fn) fn(physicalDevice, pMemoryProperties);
}

EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkGetPhysicalDeviceMemoryProperties2KHR(VkPhysicalDevice physicalDevice,
                                        VkPhysicalDeviceMemoryProperties2* pMemoryProperties) {
    auto& st = state();
    st.ensure_init();
    auto fn = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2KHR>(
        st.icd_handle ? dlsym(st.icd_handle, "vkGetPhysicalDeviceMemoryProperties2KHR") : nullptr);
    if (!fn && st.icd_handle) {
        fn = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2KHR>(
            dlsym(st.icd_handle, "vkGetPhysicalDeviceMemoryProperties2"));
    }
    if (fn) fn(physicalDevice, pMemoryProperties);
}

EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkGetPhysicalDeviceProperties2KHR(VkPhysicalDevice physicalDevice,
                                  VkPhysicalDeviceProperties2* pProperties) {
    auto& st = state();
    st.ensure_init();
    auto fn = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
        st.icd_handle ? dlsym(st.icd_handle, "vkGetPhysicalDeviceProperties2KHR") : nullptr);
    if (!fn && st.icd_handle) {
        fn = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
            dlsym(st.icd_handle, "vkGetPhysicalDeviceProperties2"));
    }
    if (fn) fn(physicalDevice, pProperties);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkCreateMetalSurfaceEXT(VkInstance instance,
                        const VkMetalSurfaceCreateInfoEXT* pCreateInfo,
                        const VkAllocationCallbacks* pAllocator,
                        VkSurfaceKHR* pSurface) {
    auto& st = state();
    st.ensure_init();
    auto fn = st.real_create_metal_surface
                  ? st.real_create_metal_surface
                  : reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(
                        st.real_gipa ? st.real_gipa(instance, "vkCreateMetalSurfaceEXT") : nullptr);
    if (!fn) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkResult res = fn(instance, pCreateInfo, pAllocator, pSurface);
    if (res == VK_SUCCESS && pSurface && *pSurface != VK_NULL_HANDLE && pCreateInfo && pCreateInfo->pLayer) {
        detroit_metalfx_register_surface_layer(*pSurface, pCreateInfo->pLayer);
    }
    return res;
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkCreateMacOSSurfaceMVK(VkInstance instance,
                        const VkMacOSSurfaceCreateInfoMVK* pCreateInfo,
                        const VkAllocationCallbacks* pAllocator,
                        VkSurfaceKHR* pSurface) {
    auto& st = state();
    st.ensure_init();
    auto fn = st.real_create_macos_surface
                  ? st.real_create_macos_surface
                  : reinterpret_cast<PFN_vkCreateMacOSSurfaceMVK>(
                        st.real_gipa ? st.real_gipa(instance, "vkCreateMacOSSurfaceMVK") : nullptr);
    if (!fn) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkResult res = fn(instance, pCreateInfo, pAllocator, pSurface);
    if (res == VK_SUCCESS && pSurface && *pSurface != VK_NULL_HANDLE && pCreateInfo && pCreateInfo->pView) {
        detroit_metalfx_register_surface_view(*pSurface, pCreateInfo->pView);
    }
    return res;
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice physicalDevice,
                                          VkSurfaceKHR surface,
                                          VkSurfaceCapabilitiesKHR* pSurfaceCapabilities) {
    auto& st = state();
    st.ensure_init();
    if (!st.real_get_surface_caps && st.icd_handle) {
        st.real_get_surface_caps = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
            dlsym(st.icd_handle, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"));
    }
    return proxy_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, pSurfaceCapabilities);
}

EXPORT_VK VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceCapabilities2KHR(VkPhysicalDevice physicalDevice,
                                           const VkPhysicalDeviceSurfaceInfo2KHR* pSurfaceInfo,
                                           VkSurfaceCapabilities2KHR* pSurfaceCapabilities) {
    auto& st = state();
    st.ensure_init();
    if (!st.real_get_surface_caps2 && st.icd_handle) {
        st.real_get_surface_caps2 = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
            dlsym(st.icd_handle, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
    }
    return proxy_vkGetPhysicalDeviceSurfaceCapabilities2KHR(physicalDevice, pSurfaceInfo, pSurfaceCapabilities);
}

EXPORT_VK VKAPI_ATTR void VKAPI_CALL
vkDestroySurfaceKHR(VkInstance instance,
                    VkSurfaceKHR surface,
                    const VkAllocationCallbacks* pAllocator) {
    auto& st = state();
    st.ensure_init();
    detroit_metalfx_unregister_surface(surface);
    {
        std::lock_guard<std::mutex> lk(st.mfx_mutex);
        st.surface_native_extents.erase(surface);
    }
    auto fn = st.real_destroy_surface
                  ? st.real_destroy_surface
                  : reinterpret_cast<PFN_vkDestroySurfaceKHR>(
                        st.real_gipa ? st.real_gipa(instance, "vkDestroySurfaceKHR") : nullptr);
    if (fn) fn(instance, surface, pAllocator);
}
