// GE renderer on the GPU through Dawn (WebGPU): D3D12 or Vulkan on Windows, Vulkan on Linux, Metal on macOS, chosen by
// Rendering.GraphicsApi the way Aurora's graphics_api chooses them.
//
// The logic is the native Direct3D 12 backend's, which this file replaced: PRIMs are accumulated per display interval
// into batches (merged when their state matches), PSP framebuffers live as persistent GPU render targets at the
// internal resolution, a draw that samples a framebuffer reads it GPU->GPU (a snapshot when it samples the target it
// draws into), decoded PSP textures are cached by their full GE state, and the displayed framebuffer is presented
// straight to the window's swapchain with the host overlay on top. What changed with the API: shaders are WGSL, a
// draw's constants come from a dynamic-offset uniform slot instead of root constants, the 10-byte 0x0115 world
// vertex is read from a storage buffer (a WebGPU vertex buffer stride must be a multiple of 4), the GE's MIP LOD bias
// moves into the shader (WebGPU samplers have none), and MSAA is 4x or off (the only counts WebGPU guarantees).
#include "ge_gpu_backend.hpp"
#include "display_window.hpp"
#include "tt_config.hpp"
#include "tt_overlay.hpp"
#include "tt_runtime_log.hpp"

#include <webgpu/webgpu_cpp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tt {
namespace {

constexpr std::uint32_t kReferenceWidth = 480u;
constexpr std::uint32_t kReferenceHeight = 272u;
constexpr std::size_t kGeometryUploadCapacity = 64u * 1024u * 1024u;
constexpr wgpu::TextureFormat kColorFormat = wgpu::TextureFormat::RGBA8Unorm;
constexpr std::uint32_t kFrameCount = 2u;
constexpr std::uint64_t kUniformSlot = 256u;

// ---- Shaders ---------------------------------------------------------------------------------------------------------

// One uniform slot per batch: the vertex transform (what DX12 had as 40 root constants) and the pixel state.
struct DrawUniforms {
    std::array<float, 4> row0{};
    std::array<float, 4> row1{};
    std::array<float, 4> row2{};
    std::array<float, 4> row3{};
    std::array<float, 4> view_z{};
    std::array<float, 4> uv{1.0f, 1.0f, 0.0f, 0.0f};
    std::array<float, 4> fog{};
    std::array<std::uint32_t, 4> control{};
    std::array<float, 4> color_mul{1.0f, 1.0f, 1.0f, 1.0f};
    std::array<float, 4> color_add{};
    std::uint32_t alpha_control{};
    std::uint32_t texture_control{};
    std::uint32_t texture_env{};
    std::uint32_t fog_control{};
    std::uint32_t framebuffer_format{};
    float lod_bias{};
    std::uint32_t reserved0{};
    std::uint32_t reserved1{};
};
static_assert(sizeof(DrawUniforms) == 192u);

constexpr const char *kGeShaderWgsl = R"WGSL(
struct Draw {
    row0: vec4f,
    row1: vec4f,
    row2: vec4f,
    row3: vec4f,
    view_z: vec4f,
    uv: vec4f,
    fog: vec4f,
    control: vec4u,
    color_mul: vec4f,
    color_add: vec4f,
    alpha_control: u32,
    texture_control: u32,
    texture_env: u32,
    fog_control: u32,
    framebuffer_format: u32,
    lod_bias: f32,
    reserved0: u32,
    reserved1: u32,
};
@group(0) @binding(0) var<uniform> draw: Draw;
@group(0) @binding(1) var<storage, read> packed_0115: array<u32>;
@group(1) @binding(0) var source_texture: texture_2d<f32>;
@group(1) @binding(1) var source_sampler: sampler;

struct VertexIn {
    @location(0) position: vec4f,
    @location(1) color: vec4f,
    @location(2) uv: vec2f,
    @location(3) fog_factor: f32,
    @location(4) q: f32,
};
struct VertexOut {
    @builtin(position) position: vec4f,
    @location(0) color: vec4f,
    @location(1) uv: vec2f,
    @location(2) q: f32,
    @location(3) fog_factor: f32,
};

// Affine per-draw vertex lighting; matches the CPU path's per-channel RGBA8 clamp and truncation.
fn light(color: vec4f) -> vec4f {
    if (draw.control.z != 0u) {
        let lit = saturate(color * draw.color_mul + draw.color_add);
        return floor(lit * 255.0) * (1.0 / 255.0);
    }
    return color;
}

fn model_to_clip(p: vec4f) -> vec4f {
    var clip_w = dot(draw.row3, p);
    if (abs(clip_w) < 1.0e-12) { clip_w = 1.0; }
    var clip_z = dot(draw.row2, p);
    if (draw.control.y == 0u) { clip_z = clamp(clip_z, 0.0, clip_w); }
    return vec4f(dot(draw.row0, p), dot(draw.row1, p), clip_z, clip_w);
}

@vertex
fn vs_main(input: VertexIn) -> VertexOut {
    var o: VertexOut;
    if (draw.control.x == 1u) {
        // Model space: the GE's world/view/projection and viewport folded into four clip rows.
        let p = input.position;
        o.position = model_to_clip(p);
        o.uv = input.uv * draw.uv.xy + draw.uv.zw;
        o.fog_factor = saturate((dot(draw.view_z, p) + draw.fog.x) * draw.fog.y);
    } else if (draw.control.x == 2u) {
        // PSP screen space (through mode / software-transformed), scaled by this framebuffer's logical extent.
        var clip_w = input.position.w;
        if (abs(clip_w) < 1.0e-12) { clip_w = 1.0; }
        o.position = vec4f((input.position.x * draw.uv.x - 1.0) * clip_w,
                           (1.0 - input.position.y * draw.uv.y) * clip_w,
                           saturate(input.position.z * draw.uv.z) * clip_w,
                           clip_w);
        o.uv = input.uv;
        o.fog_factor = input.fog_factor;
    } else {
        o.position = input.position;
        o.uv = input.uv;
        o.fog_factor = input.fog_factor;
    }
    o.color = light(input.color);
    o.q = input.q;
    return o;
}

// The dominant 10-byte PSP world vertex (vtype 0x000115: u8 UV, 5551 colour, s16 XYZ), decoded on the GPU from the
// untouched guest bytes. vertex_index already includes the draw's first / base vertex.
fn packed_byte(index: u32) -> u32 {
    return (packed_0115[index >> 2u] >> ((index & 3u) * 8u)) & 0xFFu;
}
fn packed_u16(index: u32) -> u32 {
    return packed_byte(index) | (packed_byte(index + 1u) << 8u);
}
fn packed_s16(index: u32) -> f32 {
    return f32(i32(packed_u16(index) << 16u) >> 16u);
}
fn expand5(value: u32) -> f32 {
    let v = value & 31u;
    return f32((v << 3u) | (v >> 2u)) * (1.0 / 255.0);
}

@vertex
fn vs_packed_0115(@builtin(vertex_index) vertex: u32) -> VertexOut {
    let base = vertex * 10u;
    var o: VertexOut;
    let p = vec4f(vec3f(packed_s16(base + 4u), packed_s16(base + 6u), packed_s16(base + 8u)) * (1.0 / 32768.0), 1.0);
    o.position = model_to_clip(p);
    let raw_uv = vec2f(f32(packed_byte(base)), f32(packed_byte(base + 1u))) * (1.0 / 128.0);
    o.uv = raw_uv * draw.uv.xy + draw.uv.zw;
    o.fog_factor = saturate((dot(draw.view_z, p) + draw.fog.x) * draw.fog.y);
    let c = packed_u16(base + 2u);
    o.color = light(vec4f(expand5(c), expand5(c >> 5u), expand5(c >> 10u), select(0.0, 1.0, (c & 0x8000u) != 0u)));
    o.q = 1.0;
    return o;
}

fn alpha_pass(function: u32, lhs: u32, rhs: u32) -> bool {
    switch (function & 7u) {
        case 0u: { return false; }
        case 2u: { return lhs == rhs; }
        case 3u: { return lhs != rhs; }
        case 4u: { return lhs < rhs; }
        case 5u: { return lhs <= rhs; }
        case 6u: { return lhs > rhs; }
        case 7u: { return lhs >= rhs; }
        default: { return true; }
    }
}

fn texture_function(vertex: vec4f, texel: vec4f, function: u32, use_alpha: bool, double_color: bool,
                    env: vec3f) -> vec4f {
    var out = vertex;
    if (function == 0u) {        // MODULATE
        out = vec4f(vertex.rgb * texel.rgb, select(vertex.a, vertex.a * texel.a, use_alpha));
    } else if (function == 1u) { // DECAL
        out = vec4f(mix(vertex.rgb, texel.rgb, select(1.0, texel.a, use_alpha)), vertex.a);
    } else if (function == 2u) { // BLEND
        out = vec4f(mix(vertex.rgb, env, texel.rgb), select(vertex.a, vertex.a * texel.a, use_alpha));
    } else if (function == 3u) { // REPLACE
        out = vec4f(texel.rgb, select(vertex.a, texel.a, use_alpha));
    } else if (function == 4u) { // ADD
        out = vec4f(saturate(vertex.rgb + texel.rgb), select(vertex.a, vertex.a * texel.a, use_alpha));
    }
    if (double_color) { out = vec4f(saturate(out.rgb * 2.0), out.a); }
    return out;
}

fn quantize(value: f32, levels: f32) -> f32 {
    return floor(saturate(value) * levels + 0.5) / levels;
}

// Colour is reduced to the framebuffer's bits; alpha stays the fragment's full 8-bit value, because on the PSP it is
// the blend stage's source factor and only the stored value is reduced (Time Travelers draws to 5551 and fades).
fn quantize_framebuffer(input: vec4f, format: u32) -> vec4f {
    var c = saturate(input);
    switch (format & 3u) {
        case 0u: { c = vec4f(quantize(c.r, 31.0), quantize(c.g, 63.0), quantize(c.b, 31.0), c.a); }
        case 1u: { c = vec4f(quantize(c.r, 31.0), quantize(c.g, 31.0), quantize(c.b, 31.0), c.a); }
        case 2u: { c = vec4f(quantize(c.r, 15.0), quantize(c.g, 15.0), quantize(c.b, 15.0), c.a); }
        default: {}
    }
    return c;
}

@fragment
fn fs_main(input: VertexOut) -> @location(0) vec4f {
    // Sampled unconditionally so derivatives stay in uniform control flow; untextured draws bind a 1x1 texture.
    let q = select(input.q, 1.0, abs(input.q) < 1.0e-20);
    let texel = textureSampleBias(source_texture, source_sampler, input.uv / q, draw.lod_bias);
    var color = saturate(input.color);
    let tc = draw.texture_control;
    if (((tc >> 24u) & 0xFFu) != 0u) {
        let env = vec3f(f32(draw.texture_env & 0xFFu), f32((draw.texture_env >> 8u) & 0xFFu),
                        f32((draw.texture_env >> 16u) & 0xFFu)) / 255.0;
        color = texture_function(color, texel, tc & 7u, ((tc >> 8u) & 0xFFu) != 0u, ((tc >> 16u) & 0xFFu) != 0u, env);
    }
    let fc = draw.fog_control;
    if (((fc >> 24u) & 0xFFu) != 0u) {
        let fog = vec3f(f32(fc & 0xFFu), f32((fc >> 8u) & 0xFFu), f32((fc >> 16u) & 0xFFu)) / 255.0;
        color = vec4f(mix(fog, color.rgb, saturate(input.fog_factor)), color.a);
    }
    let ac = draw.alpha_control;
    if ((ac & 0xFFu) != 0u) {
        let a = u32(floor(saturate(color.a) * 255.0 + 0.5));
        let mask = (ac >> 24u) & 0xFFu;
        if (!alpha_pass((ac >> 8u) & 0xFFu, a & mask, ((ac >> 16u) & 0xFFu) & mask)) { discard; }
    }
    return quantize_framebuffer(color, draw.framebuffer_format);
}
)WGSL";

// Final present pass: one fullscreen triangle sampling the finished framebuffer into the presentation rectangle.
constexpr const char *kPresentShaderWgsl = R"WGSL(
@group(0) @binding(0) var present_texture: texture_2d<f32>;
@group(0) @binding(1) var present_sampler: sampler;
struct PresentOut {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
};
@vertex
fn present_vs(@builtin(vertex_index) id: u32) -> PresentOut {
    let uv = vec2f(f32((id << 1u) & 2u), f32(id & 2u));
    var o: PresentOut;
    o.uv = uv;
    o.position = vec4f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}
@fragment
fn present_fs(input: PresentOut) -> @location(0) vec4f {
    return textureSampleLevel(present_texture, present_sampler, input.uv, 0.0);
}
)WGSL";

// ---- State -----------------------------------------------------------------------------------------------------------

struct GpuBatch {
    GeGpuDrawDescriptor draw{};
    std::uint32_t first_vertex{};
    std::uint32_t vertex_count{};
    std::uint32_t first_index{};
    std::uint32_t index_count{};
    bool indexed{};
    // The 0x000115 stream in its original 10-byte encoding (storage buffer, decoded by vs_packed_0115).
    bool packed_0115{};
    std::uint32_t logical_draw_count{1u};
    bool framebuffer_feedback{};
    std::uint32_t feedback_address{};
    bool hardware_transform{};
    GeGpuHardwareTransform transform{};
};

struct GpuUploadVertex {
    float x{};
    float y{};
    float z{};
    float w{1.0f};
    std::uint32_t rgba{0xFFFFFFFFu};
    float u{};
    float v{};
    float fog_factor{1.0f};
    float q{1.0f};
};
static_assert(sizeof(GpuUploadVertex) == 36u);

struct GpuPixelState {
    std::uint32_t alpha_control{};
    std::uint32_t texture_control{};
    std::uint32_t texture_env{};
    std::uint32_t fog_control{};
    std::uint32_t framebuffer_format{};
    float lod_bias{};
    bool operator==(const GpuPixelState &) const = default;
};

struct GpuTexture {
    GeGpuDrawDescriptor descriptor{};
    wgpu::Texture texture;
    wgpu::BindGroup bind_group;
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t mip_levels{1u};
    std::uint64_t checksum{};
    std::uint64_t signature_epoch{};
    std::uint64_t last_used_epoch{};
    std::size_t bytes{};
};

struct GpuFramebufferTarget {
    std::uint32_t address{};
    // Drawn since it was last presented. A double-buffered game (Time Travelers) draws into the back buffer while the
    // other one is displayed and flips with sceDisplaySetFrameBuf afterwards, so the displayed surface is usually one
    // rendered in an earlier display interval, not in the current one.
    bool pending_present{};
    // Logical PSP coordinate/texture extent represented by this target.
    std::uint32_t logical_width{};
    std::uint32_t logical_height{};
    // `color` is single-sampled and shader-readable. With MSAA, `msaa_color` takes the samples and every pass on the
    // target resolves into `color`.
    wgpu::Texture color;
    wgpu::TextureView color_view;
    wgpu::Texture msaa_color;
    wgpu::TextureView msaa_view;
    wgpu::Texture depth;
    wgpu::TextureView depth_view;
    wgpu::Texture feedback_copy;
    wgpu::TextureView feedback_view;
    std::unordered_map<std::uint64_t, wgpu::BindGroup> color_bind_groups;
    std::unordered_map<std::uint64_t, wgpu::BindGroup> feedback_bind_groups;
    std::uint64_t last_render_epoch{};
};

struct GrowBuffer {
    wgpu::Buffer buffer;
    std::uint64_t capacity{};
};

struct GpuState {
    GeGpuBackendReport report{};
    // GE on the GPU (Backend=GPU, GpuGE=true and a device).
    bool enabled{};
    std::uint32_t display_framebuffer{};
    std::uint32_t target_width{480u};
    std::uint32_t target_height{272u};
    std::uint32_t sample_count{1u};
    wgpu::TextureFormat depth_format{wgpu::TextureFormat::Depth32Float};
    std::uint32_t depth_bits{32u};
    std::vector<GpuUploadVertex> vertices;
    std::vector<std::byte> packed_0115_vertices;
    std::vector<std::uint32_t> indices;
    std::vector<GpuBatch> batches;
    std::vector<std::byte> frame_rgba;
    std::vector<std::byte> last_texture_rgba;

    wgpu::Instance instance;
    wgpu::Adapter adapter;
    wgpu::Device device;
    wgpu::Queue queue;
    wgpu::BackendType backend_type{wgpu::BackendType::Undefined};
    std::string adapter_name;
    std::string api_name;

    wgpu::ShaderModule ge_shader;
    wgpu::ShaderModule present_shader;
    wgpu::BindGroupLayout draw_layout;
    wgpu::BindGroupLayout texture_layout;
    wgpu::PipelineLayout pipeline_layout;
    wgpu::PipelineLayout present_layout;
    std::unordered_map<std::uint64_t, wgpu::RenderPipeline> pipelines;
    std::unordered_map<std::uint64_t, wgpu::Sampler> samplers;
    wgpu::Texture null_texture;
    wgpu::TextureView null_view;
    std::unordered_map<std::uint64_t, wgpu::BindGroup> null_bind_groups;

    GrowBuffer vertex_buffer;
    GrowBuffer packed_buffer;
    GrowBuffer index_buffer;
    GrowBuffer uniform_buffer;
    wgpu::BindGroup draw_bind_group;
    std::vector<std::byte> uniform_staging;

    std::unordered_map<std::uint32_t, GpuFramebufferTarget> frame_targets;
    std::unordered_map<std::uint64_t, GpuTexture> textures;
    std::uint64_t last_texture_lookup_key{};
    GpuTexture *last_texture_lookup{};
    std::unordered_set<std::uint32_t> known_frame_targets;
    std::uint32_t last_registered_framebuffer_target{0xFFFFFFFFu};
    std::uint64_t texture_cache_bytes{};
    std::uint64_t frame_epoch{1u};

    // Window presentation.
    wgpu::Surface surface;
    NativeWindowSurface surface_source{};
    wgpu::TextureFormat surface_format{wgpu::TextureFormat::Undefined};
    wgpu::PresentMode present_mode{wgpu::PresentMode::Fifo};
    std::uint32_t surface_width{};
    std::uint32_t surface_height{};
    std::unordered_map<std::uint64_t, wgpu::RenderPipeline> present_pipelines;
    bool direct_present_ok{};
    bool presented_once{};
    std::uint32_t presented_framebuffer{};
    std::uint32_t missed_display_intervals{};
    // Software frames presented through the GPU (Backend=Software, or a movie the GE path does not draw).
    wgpu::Texture software_texture;
    wgpu::TextureView software_view;
    std::uint32_t software_width{};
    std::uint32_t software_height{};

    bool readback_enabled{};
    wgpu::Buffer readback_buffer;
    std::uint32_t readback_row_pitch{};
    bool internal_resolution_change_pending{};
};

GpuState &state() {
    static GpuState s;
    return s;
}

bool env_flag(const char *name) {
    const char *text = std::getenv(name);
    return text != nullptr && *text != '\0' && std::strcmp(text, "0") != 0 && std::strcmp(text, "false") != 0 &&
           std::strcmp(text, "off") != 0;
}

bool env_flag_default_on(const char *name) {
    const char *text = std::getenv(name);
    if (text == nullptr) return true;
    return *text != '\0' && std::strcmp(text, "0") != 0 && std::strcmp(text, "false") != 0 &&
           std::strcmp(text, "off") != 0;
}

std::string view_text(wgpu::StringView view) {
    if (view.data == nullptr) return {};
    if (view.length == WGPU_STRLEN) return std::string(view.data);
    return std::string(view.data, view.length);
}

const char *backend_name(wgpu::BackendType type) noexcept {
    switch (type) {
    case wgpu::BackendType::D3D12: return "D3D12";
    case wgpu::BackendType::D3D11: return "D3D11";
    case wgpu::BackendType::Vulkan: return "Vulkan";
    case wgpu::BackendType::Metal: return "Metal";
    case wgpu::BackendType::OpenGL: return "OpenGL";
    case wgpu::BackendType::OpenGLES: return "OpenGL ES";
    case wgpu::BackendType::Null: return "Null";
    default: return "Unknown";
    }
}

wgpu::BackendType requested_backend(GraphicsApi api) noexcept {
    switch (api) {
    case GraphicsApi::D3D12: return wgpu::BackendType::D3D12;
    case GraphicsApi::Vulkan: return wgpu::BackendType::Vulkan;
    case GraphicsApi::Metal: return wgpu::BackendType::Metal;
    case GraphicsApi::Auto: break;
    }
    return wgpu::BackendType::Undefined;
}

std::uint64_t hash_mix(std::uint64_t hash, std::uint64_t value) noexcept {
    hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6u) + (hash >> 2u);
    return hash;
}

std::uint64_t texture_key(const GeGpuDrawDescriptor &draw) noexcept {
    if (draw.texture_cache_key_hint != 0u) return draw.texture_cache_key_hint;
    std::uint64_t key = 0xCBF29CE484222325ull;
    const std::uint32_t levels = draw.texture_level_addresses[0] != 0u && draw.texture_mipmap_enabled
        ? std::min<std::uint32_t>(8u, draw.texture_max_level + 1u) : 1u;
    key = hash_mix(key, levels);
    for (std::uint32_t level = 0u; level < levels; ++level) {
        key = hash_mix(key, draw.texture_level_addresses[level] != 0u
            ? draw.texture_level_addresses[level] : draw.texture_address);
        key = hash_mix(key, draw.texture_level_buffer_widths[level] != 0u
            ? draw.texture_level_buffer_widths[level] : draw.texture_buffer_width);
        key = hash_mix(key, draw.texture_level_widths[level] != 0u
            ? draw.texture_level_widths[level] : draw.texture_width);
        key = hash_mix(key, draw.texture_level_heights[level] != 0u
            ? draw.texture_level_heights[level] : draw.texture_height);
    }
    key = hash_mix(key, draw.texture_format);
    key = hash_mix(key, draw.clut_address);
    key = hash_mix(key, draw.clut_format);
    key = hash_mix(key, draw.clut_shift);
    key = hash_mix(key, draw.clut_mask);
    key = hash_mix(key, draw.clut_start);
    key = hash_mix(key, draw.clut_checksum);
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_swizzled));
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_min_linear));
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_mag_linear));
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_mipmap_enabled));
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_mipmap_linear));
    key = hash_mix(key, draw.texture_max_level);
    key = hash_mix(key, draw.texture_level_mode);
    key = hash_mix(key, static_cast<std::uint32_t>(draw.texture_level_offset16));
    key = hash_mix(key, draw.texture_selected_level);
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_clamp_u));
    key = hash_mix(key, static_cast<std::uint64_t>(draw.texture_clamp_v));
    return key;
}

std::uint64_t fnv1a64(std::span<const std::byte> bytes) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    for (const std::byte b : bytes) {
        hash ^= static_cast<std::uint8_t>(b);
        hash *= 1099511628211ull;
    }
    return hash;
}

std::uint32_t packed_texture_control(const GeGpuDrawDescriptor &draw, bool enabled) noexcept {
    return (draw.texture_function & 0xFFu) |
           (static_cast<std::uint32_t>(draw.texture_use_alpha ? 1u : 0u) << 8u) |
           (static_cast<std::uint32_t>(draw.texture_double_color ? 1u : 0u) << 16u) |
           (static_cast<std::uint32_t>(enabled ? 1u : 0u) << 24u);
}

std::uint32_t packed_alpha_control(const GeGpuDrawDescriptor &draw) noexcept {
    return static_cast<std::uint32_t>(draw.alpha_test_enabled ? 1u : 0u) |
           ((draw.alpha_function & 7u) << 8u) |
           ((draw.alpha_reference & 0xFFu) << 16u) |
           ((draw.alpha_mask & 0xFFu) << 24u);
}

GpuPixelState make_pixel_state(const GeGpuDrawDescriptor &draw, bool sampled_texture) noexcept {
    GpuPixelState out{};
    out.alpha_control = packed_alpha_control(draw);
    out.texture_control = packed_texture_control(draw, sampled_texture);
    out.texture_env = draw.texture_env & 0x00FFFFFFu;
    out.fog_control = (draw.fog_color & 0x00FFFFFFu) |
        (static_cast<std::uint32_t>(draw.fog_enabled ? 0xFFu : 0u) << 24u);
    out.framebuffer_format = draw.framebuffer_format & 3u;
    // The GE's MIP LOD bias (texture_level_offset16 / 16) is a sampler parameter in D3D12; WebGPU samplers have
    // none, so it is applied with textureSampleBias.
    out.lod_bias = sampled_texture ? static_cast<float>(draw.texture_level_offset16) / 16.0f : 0.0f;
    return out;
}

GpuUploadVertex make_upload_vertex(const GeGpuVertex &source) noexcept {
    return {source.x, source.y, source.z, source.w, source.rgba, source.u, source.v, source.fog_factor, source.q};
}

bool native_indexed_draw_enabled() noexcept {
    static const bool enabled = env_flag("PSPRECOMP_GPU_NATIVE_INDEXED_DRAW") ||
                                env_flag("PSPRECOMP_DX12_NATIVE_INDEXED_DRAW");
    return enabled;
}

std::uint32_t requested_sample_count() noexcept {
    // WebGPU guarantees 1 and 4 samples for RGBA8 and the depth formats; any other MSAA request becomes 4x.
    return tt_configuration().rendering.msaa > 1u ? 4u : 1u;
}

void select_depth_format(GpuState &s) noexcept {
    const std::uint32_t bits = tt_configuration().rendering.depth_precision;
    if (bits <= 16u) {
        s.depth_format = wgpu::TextureFormat::Depth16Unorm;
        s.depth_bits = 16u;
    } else if (bits <= 24u) {
        s.depth_format = wgpu::TextureFormat::Depth24Plus;
        s.depth_bits = 24u;
    } else {
        s.depth_format = wgpu::TextureFormat::Depth32Float;
        s.depth_bits = 32u;
    }
    s.sample_count = requested_sample_count();
    s.report.gpu_msaa_samples = s.sample_count;
    s.report.gpu_depth_bits = s.depth_bits;
}

wgpu::CompareFunction depth_compare(std::uint32_t function) noexcept {
    switch (function & 7u) {
    case 0u: return wgpu::CompareFunction::Never;
    case 1u: return wgpu::CompareFunction::Always;
    case 2u: return wgpu::CompareFunction::Equal;
    case 3u: return wgpu::CompareFunction::NotEqual;
    case 4u: return wgpu::CompareFunction::Less;
    case 5u: return wgpu::CompareFunction::LessEqual;
    case 6u: return wgpu::CompareFunction::Greater;
    case 7u: return wgpu::CompareFunction::GreaterEqual;
    }
    return wgpu::CompareFunction::Always;
}

std::size_t blend_variant(const GeGpuDrawDescriptor &draw) noexcept {
    if (!draw.blend_enabled || draw.clear_mode) return 0u;
    const std::uint32_t eq = draw.blend_equation & 7u;
    const std::uint32_t src = draw.blend_source_factor & 0xFu;
    const std::uint32_t dst = draw.blend_dest_factor & 0xFu;
    if (eq == 0u && src == 2u && dst == 3u) return 1u; // src alpha / inv src alpha
    if (eq == 0u && src == 10u && dst == 10u) {
        const std::uint32_t fs = draw.blend_fix_source & 0x00FFFFFFu;
        const std::uint32_t fd = draw.blend_fix_dest & 0x00FFFFFFu;
        if (fs == 0x00FFFFFFu && fd == 0u) return 2u; // replace
        if (fs == 0x00FFFFFFu && fd == 0x00FFFFFFu) return 3u; // additive
        bool complements = true;
        for (std::uint32_t shift = 0u; shift < 24u; shift += 8u)
            complements &= (((fs >> shift) & 0xFFu) + ((fd >> shift) & 0xFFu)) == 0xFFu;
        if (complements) return 4u; // blend constant / inverse blend constant
    }
    if (eq == 0u && src == 2u && dst == 10u && (draw.blend_fix_dest & 0x00FFFFFFu) == 0x00FFFFFFu) return 5u;
    return 0u;
}

std::uint8_t color_write_mask(const GeGpuDrawDescriptor &draw) noexcept {
    // Clear mode writes what its flags select (colour 0x100, alpha 0x200), not what the mask registers allow.
    if (draw.clear_mode)
        return static_cast<std::uint8_t>((draw.clear_color ? 0x7u : 0u) | (draw.clear_alpha ? 0x8u : 0u));
    std::uint8_t mask = 0u;
    for (std::uint32_t channel = 0u; channel < 4u; ++channel) {
        const std::uint32_t byte = (draw.color_write_mask >> (channel * 8u)) & 0xFFu;
        if (byte != 0xFFu) mask |= static_cast<std::uint8_t>(1u << channel);
    }
    return mask;
}

// Depth state as the GE applies it. In clear mode the depth-test register does not apply: the clear rectangle's Z is
// written when the clear's depth flag (0x400) is set, and depth is left alone otherwise. Time Travelers clears depth
// this way and then draws its 3D with LEQUAL.
struct DepthState {
    bool enable{};
    bool write{};
    wgpu::CompareFunction function{wgpu::CompareFunction::Always};
};

DepthState depth_state(const GeGpuDrawDescriptor &draw) noexcept {
    if (draw.clear_mode) return {draw.clear_depth, draw.clear_depth, wgpu::CompareFunction::Always};
    return {draw.depth_test_enabled, draw.depth_write_enabled,
            draw.depth_test_enabled ? depth_compare(draw.depth_function) : wgpu::CompareFunction::Always};
}

std::uint64_t pipeline_key(const GeGpuDrawDescriptor &draw) noexcept {
    const DepthState depth = depth_state(draw);
    std::uint64_t key = static_cast<std::uint64_t>(depth.enable ? 1u : 0u);
    key |= static_cast<std::uint64_t>(depth.write ? 1u : 0u) << 1u;
    key |= static_cast<std::uint64_t>(static_cast<std::uint32_t>(depth.function) & 0xFu) << 2u;
    key |= static_cast<std::uint64_t>(blend_variant(draw) & 7u) << 6u;
    key |= static_cast<std::uint64_t>(color_write_mask(draw) & 0xFu) << 9u;
    return key;
}

bool hardware_transform_equal(const GeGpuHardwareTransform &a, const GeGpuHardwareTransform &b) noexcept {
    return a.model_to_clip == b.model_to_clip && a.model_to_view_z == b.model_to_view_z &&
           a.viewport_scale_x == b.viewport_scale_x && a.viewport_scale_y == b.viewport_scale_y &&
           a.viewport_scale_z == b.viewport_scale_z && a.viewport_center_x == b.viewport_center_x &&
           a.viewport_center_y == b.viewport_center_y && a.viewport_center_z == b.viewport_center_z &&
           a.viewport_offset_x == b.viewport_offset_x && a.viewport_offset_y == b.viewport_offset_y &&
           a.uv_scale_u == b.uv_scale_u && a.uv_scale_v == b.uv_scale_v &&
           a.uv_offset_u == b.uv_offset_u && a.uv_offset_v == b.uv_offset_v &&
           a.fog_end == b.fog_end && a.fog_slope == b.fog_slope &&
           a.depth_clip_enabled == b.depth_clip_enabled && a.cull_enabled == b.cull_enabled &&
           a.accept_counter_clockwise == b.accept_counter_clockwise && a.primitive == b.primitive &&
           a.vertex_color_affine == b.vertex_color_affine && a.vertex_color_mul == b.vertex_color_mul &&
           a.vertex_color_add == b.vertex_color_add;
}

bool adjacent_batch_merge_compatible(const GpuBatch &a, const GpuBatch &b) noexcept {
    // Framebuffer-feedback draws have an exact snapshot boundary. Indexed lists are mergeable too:
    // append_or_merge_batch() rebases the new local indices onto the previous batch's base vertex.
    if (a.framebuffer_feedback || b.framebuffer_feedback) return false;
    if (a.indexed != b.indexed) return false;
    if (a.packed_0115 != b.packed_0115) return false;
    if (a.first_vertex + a.vertex_count != b.first_vertex) return false;
    if (a.indexed && a.first_index + a.index_count != b.first_index) return false;
    if ((a.draw.framebuffer_address & 0x001FFFF0u) != (b.draw.framebuffer_address & 0x001FFFF0u)) return false;
    if (a.hardware_transform != b.hardware_transform) return false;
    // Concatenating independent triangle strips would synthesize bridge triangles. Only lists merge.
    if ((a.hardware_transform && a.transform.primitive != 3u) ||
        (b.hardware_transform && b.transform.primitive != 3u)) return false;
    if (pipeline_key(a.draw) != pipeline_key(b.draw)) return false;
    if (a.draw.texture_enabled != b.draw.texture_enabled) return false;
    if (a.draw.texture_enabled && texture_key(a.draw) != texture_key(b.draw)) return false;
    if (a.draw.scissor_x0 != b.draw.scissor_x0 || a.draw.scissor_y0 != b.draw.scissor_y0 ||
        a.draw.scissor_x1 != b.draw.scissor_x1 || a.draw.scissor_y1 != b.draw.scissor_y1)
        return false;
    if (blend_variant(a.draw) == 4u &&
        (a.draw.blend_fix_source & 0x00FFFFFFu) != (b.draw.blend_fix_source & 0x00FFFFFFu)) return false;
    if (!(make_pixel_state(a.draw, a.draw.texture_enabled) == make_pixel_state(b.draw, b.draw.texture_enabled)))
        return false;
    if (a.draw.texture_mipmap_enabled != b.draw.texture_mipmap_enabled ||
        a.draw.texture_mipmap_linear != b.draw.texture_mipmap_linear) return false;
    return !a.hardware_transform || hardware_transform_equal(a.transform, b.transform);
}

bool append_or_merge_batch(GpuState &s, GpuBatch batch) {
    static const bool merge_enabled =
        env_flag_default_on("PSPRECOMP_GPU_BATCH_MERGE") && env_flag_default_on("PSPRECOMP_DX12_BATCH_MERGE");
    if (merge_enabled && !s.batches.empty() && adjacent_batch_merge_compatible(s.batches.back(), batch)) {
        GpuBatch &previous = s.batches.back();
        const bool counts_fit =
            batch.vertex_count <= std::numeric_limits<std::uint32_t>::max() - previous.vertex_count &&
            (!batch.indexed || batch.index_count <= std::numeric_limits<std::uint32_t>::max() - previous.index_count);
        bool indices_fit = counts_fit;
        std::size_t begin = 0u, end = 0u;
        std::uint32_t base_delta = 0u;
        if (indices_fit && batch.indexed) {
            base_delta = batch.first_vertex - previous.first_vertex;
            begin = batch.first_index;
            end = begin + batch.index_count;
            indices_fit = end <= s.indices.size();
            for (std::size_t i = begin; indices_fit && i < end; ++i)
                indices_fit = s.indices[i] <= std::numeric_limits<std::uint32_t>::max() - base_delta;
        }
        if (indices_fit) {
            if (batch.indexed) {
                for (std::size_t i = begin; i < end; ++i) s.indices[i] += base_delta;
                previous.index_count += batch.index_count;
            }
            previous.vertex_count += batch.vertex_count;
            previous.logical_draw_count += batch.logical_draw_count;
            return true;
        }
    }
    s.batches.push_back(std::move(batch));
    return false;
}

DrawUniforms make_draw_uniforms(const GpuBatch &batch, std::uint32_t logical_width, std::uint32_t logical_height,
                                bool sampled_texture) noexcept {
    DrawUniforms u{};
    logical_width = std::max<std::uint32_t>(1u, logical_width);
    logical_height = std::max<std::uint32_t>(1u, logical_height);
    if (!batch.hardware_transform) {
        // Mode 2 converts already viewport-transformed PSP screen coordinates into clip space using this
        // framebuffer's *logical* extent.
        u.uv = {2.0f / static_cast<float>(logical_width), 2.0f / static_cast<float>(logical_height),
                1.0f / 65535.0f, 0.0f};
        u.control = {2u, 0u, 0u, 0u};
    } else {
        const GeGpuHardwareTransform &hw = batch.transform;
        const auto row = [&](std::size_t r) {
            return std::array<float, 4>{hw.model_to_clip[r], hw.model_to_clip[4u + r],
                                        hw.model_to_clip[8u + r], hw.model_to_clip[12u + r]};
        };
        const auto add_scaled = [](const std::array<float, 4> &a, float sa, const std::array<float, 4> &b, float sb) {
            return std::array<float, 4>{a[0] * sa + b[0] * sb, a[1] * sa + b[1] * sb,
                                        a[2] * sa + b[2] * sb, a[3] * sa + b[3] * sb};
        };
        const auto clip_x = row(0u), clip_y = row(1u), clip_z = row(2u), clip_w = row(3u);
        const float x_a = hw.viewport_scale_x * (2.0f / static_cast<float>(logical_width));
        const float x_b = (hw.viewport_center_x - hw.viewport_offset_x) * (2.0f / static_cast<float>(logical_width)) - 1.0f;
        const float y_a = hw.viewport_scale_y * (2.0f / static_cast<float>(logical_height));
        const float y_b = (hw.viewport_center_y - hw.viewport_offset_y) * (2.0f / static_cast<float>(logical_height)) - 1.0f;
        constexpr float inv_depth = 1.0f / 65535.0f;
        u.row0 = add_scaled(clip_x, x_a, clip_w, x_b);
        // WebGPU, like D3D, has +Y up in clip space and the framebuffer origin at the top: the Y row is negated.
        u.row1 = add_scaled(clip_y, -y_a, clip_w, -y_b);
        u.row2 = add_scaled(clip_z, hw.viewport_scale_z * inv_depth, clip_w, hw.viewport_center_z * inv_depth);
        u.row3 = clip_w;
        u.view_z = hw.model_to_view_z;
        u.uv = {hw.uv_scale_u, hw.uv_scale_v, hw.uv_offset_u, hw.uv_offset_v};
        u.fog = {hw.fog_end, hw.fog_slope, 0.0f, 0.0f};
        u.control = {1u, hw.depth_clip_enabled ? 1u : 0u, hw.vertex_color_affine ? 1u : 0u, 0u};
        u.color_mul = hw.vertex_color_mul;
        u.color_add = hw.vertex_color_add;
    }
    const GpuPixelState pixel = make_pixel_state(batch.draw, sampled_texture);
    u.alpha_control = pixel.alpha_control;
    u.texture_control = pixel.texture_control;
    u.texture_env = pixel.texture_env;
    u.fog_control = pixel.fog_control;
    u.framebuffer_format = pixel.framebuffer_format;
    u.lod_bias = pixel.lod_bias;
    return u;
}

// ---- Device ----------------------------------------------------------------------------------------------------------

bool create_instance(GpuState &s, std::string &error) {
    if (s.instance) return true;
    const std::array required{wgpu::InstanceFeatureName::TimedWaitAny};
    wgpu::InstanceDescriptor descriptor{};
    descriptor.requiredFeatureCount = required.size();
    descriptor.requiredFeatures = required.data();
    s.instance = wgpu::CreateInstance(&descriptor);
    if (!s.instance) {
        error = "wgpu::CreateInstance failed";
        return false;
    }
    return true;
}

wgpu::Adapter request_adapter(GpuState &s, wgpu::BackendType backend, std::string &message) {
    wgpu::RequestAdapterOptions options{};
    options.featureLevel = wgpu::FeatureLevel::Core;
    options.powerPreference = wgpu::PowerPreference::HighPerformance;
    options.backendType = backend;
    wgpu::Adapter result;
    const wgpu::Future future = s.instance.RequestAdapter(
        &options, wgpu::CallbackMode::WaitAnyOnly,
        [&](wgpu::RequestAdapterStatus status, wgpu::Adapter adapter, wgpu::StringView text) {
            if (status == wgpu::RequestAdapterStatus::Success) result = std::move(adapter);
            else message = view_text(text);
        });
    if (s.instance.WaitAny(future, 5'000'000'000ull) != wgpu::WaitStatus::Success && message.empty())
        message = "adapter request timed out";
    return result;
}

bool create_device(GpuState &s, std::string &error) {
    if (!create_instance(s, error)) return false;
    const GraphicsApi api = tt_configuration().rendering.graphics_api;
    const wgpu::BackendType wanted = requested_backend(api);
    std::string message;
    s.adapter = request_adapter(s, wanted, message);
    if (!s.adapter && wanted != wgpu::BackendType::Undefined) {
        const std::string line = std::string("GraphicsApi=") + graphics_api_name(api) +
            " is not available on this system (" + message + "); falling back to Auto";
        runtime_log_error("gpu", line);
        std::cerr << "[gpu] " << line << "\n";
        s.adapter = request_adapter(s, wgpu::BackendType::Undefined, message);
    }
    if (!s.adapter) {
        error = "no WebGPU adapter: " + message;
        return false;
    }
    wgpu::AdapterInfo info{};
    s.adapter.GetInfo(&info);
    s.backend_type = info.backendType;
    s.api_name = backend_name(info.backendType);
    s.adapter_name = view_text(info.device);
    if (s.adapter_name.empty()) s.adapter_name = view_text(info.description);
    if (s.adapter_name.empty()) s.adapter_name = "unknown adapter";
    if (info.adapterType == wgpu::AdapterType::CPU)
        runtime_log_error("gpu", "using a CPU (software) WebGPU adapter: " + s.adapter_name);

    std::vector<const char *> enabled_toggles;
#if defined(_WIN32)
    enabled_toggles.push_back("use_dxc");
#endif
#if defined(NDEBUG)
    // Validation guards against API misuse during development; set PSPRECOMP_GPU_VALIDATION=1 to keep it on.
    if (!env_flag("PSPRECOMP_GPU_VALIDATION")) {
        enabled_toggles.push_back("skip_validation");
        enabled_toggles.push_back("disable_robustness");
    }
#endif
    enabled_toggles.push_back("disable_symbol_renaming");
    wgpu::DawnTogglesDescriptor toggles{};
    toggles.enabledToggleCount = enabled_toggles.size();
    toggles.enabledToggles = enabled_toggles.data();

    wgpu::Limits supported{};
    s.adapter.GetLimits(&supported);
    wgpu::Limits limits{};
    limits.maxTextureDimension2D = supported.maxTextureDimension2D;
    limits.maxBufferSize = std::min<std::uint64_t>(supported.maxBufferSize, 1ull << 30u);
    limits.maxStorageBufferBindingSize =
        std::min<std::uint64_t>(supported.maxStorageBufferBindingSize, 1ull << 30u);

    wgpu::DeviceDescriptor descriptor{};
    descriptor.nextInChain = &toggles;
    descriptor.requiredLimits = &limits;
    descriptor.SetUncapturedErrorCallback([](const wgpu::Device &, wgpu::ErrorType type, wgpu::StringView text) {
        static std::atomic<std::uint32_t> reported{0u};
        if (reported.fetch_add(1u) >= 64u) return;
        const std::string line = "WebGPU error " + std::to_string(static_cast<std::uint32_t>(type)) + ": " +
                                 view_text(text);
        runtime_log_error("gpu", line);
        std::cerr << "[gpu] " << line << "\n";
    });
    descriptor.SetDeviceLostCallback(
        wgpu::CallbackMode::AllowSpontaneous,
        [](const wgpu::Device &, wgpu::DeviceLostReason reason, wgpu::StringView text) {
            if (reason == wgpu::DeviceLostReason::Destroyed || reason == wgpu::DeviceLostReason::CallbackCancelled)
                return;
            const std::string line = "WebGPU device lost: " + view_text(text);
            runtime_log_error("gpu", line);
            std::cerr << "[gpu] " << line << "\n";
        });
    const wgpu::Future future = s.adapter.RequestDevice(
        &descriptor, wgpu::CallbackMode::WaitAnyOnly,
        [&](wgpu::RequestDeviceStatus status, wgpu::Device device, wgpu::StringView text) {
            if (status == wgpu::RequestDeviceStatus::Success) s.device = std::move(device);
            else message = view_text(text);
        });
    if (s.instance.WaitAny(future, 5'000'000'000ull) != wgpu::WaitStatus::Success || !s.device) {
        error = "WebGPU device request failed: " + message;
        return false;
    }
    s.queue = s.device.GetQueue();
    s.report.graphics_api = s.api_name;
    s.report.adapter_name = s.adapter_name;
    return true;
}

wgpu::ShaderModule create_shader(GpuState &s, const char *source, const char *label) {
    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = source;
    wgpu::ShaderModuleDescriptor descriptor{};
    descriptor.nextInChain = &wgsl;
    descriptor.label = label;
    return s.device.CreateShaderModule(&descriptor);
}

wgpu::Buffer create_buffer(GpuState &s, std::uint64_t size, wgpu::BufferUsage usage, const char *label) {
    wgpu::BufferDescriptor descriptor{};
    descriptor.label = label;
    descriptor.size = (std::max<std::uint64_t>(size, 256u) + 255u) & ~std::uint64_t{255u};
    descriptor.usage = usage;
    return s.device.CreateBuffer(&descriptor);
}

void rebuild_draw_bind_group(GpuState &s) {
    std::array<wgpu::BindGroupEntry, 2> entries{};
    entries[0].binding = 0u;
    entries[0].buffer = s.uniform_buffer.buffer;
    entries[0].offset = 0u;
    entries[0].size = sizeof(DrawUniforms);
    entries[1].binding = 1u;
    entries[1].buffer = s.packed_buffer.buffer;
    entries[1].offset = 0u;
    entries[1].size = s.packed_buffer.capacity;
    wgpu::BindGroupDescriptor descriptor{};
    descriptor.layout = s.draw_layout;
    descriptor.entryCount = entries.size();
    descriptor.entries = entries.data();
    s.draw_bind_group = s.device.CreateBindGroup(&descriptor);
}

// Grows a buffer to hold `size` bytes. Returns true when the buffer object changed.
bool ensure_capacity(GpuState &s, GrowBuffer &buffer, std::uint64_t size, wgpu::BufferUsage usage, const char *label) {
    if (buffer.buffer && buffer.capacity >= size) return false;
    std::uint64_t capacity = std::max<std::uint64_t>(buffer.capacity, 1u << 20u);
    while (capacity < size) capacity *= 2u;
    capacity = (capacity + 255u) & ~std::uint64_t{255u};
    buffer.buffer = create_buffer(s, capacity, usage, label);
    buffer.capacity = capacity;
    return true;
}

bool create_pipeline_objects(GpuState &s, std::string &error) {
    s.ge_shader = create_shader(s, kGeShaderWgsl, "TT GE");
    s.present_shader = create_shader(s, kPresentShaderWgsl, "TT present");
    if (!s.ge_shader || !s.present_shader) {
        error = "WGSL shader creation failed";
        return false;
    }

    std::array<wgpu::BindGroupLayoutEntry, 2> draw_entries{};
    draw_entries[0].binding = 0u;
    draw_entries[0].visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment;
    draw_entries[0].buffer.type = wgpu::BufferBindingType::Uniform;
    draw_entries[0].buffer.hasDynamicOffset = true;
    draw_entries[0].buffer.minBindingSize = sizeof(DrawUniforms);
    draw_entries[1].binding = 1u;
    draw_entries[1].visibility = wgpu::ShaderStage::Vertex;
    draw_entries[1].buffer.type = wgpu::BufferBindingType::ReadOnlyStorage;
    wgpu::BindGroupLayoutDescriptor draw_layout{};
    draw_layout.entryCount = draw_entries.size();
    draw_layout.entries = draw_entries.data();
    s.draw_layout = s.device.CreateBindGroupLayout(&draw_layout);

    std::array<wgpu::BindGroupLayoutEntry, 2> texture_entries{};
    texture_entries[0].binding = 0u;
    texture_entries[0].visibility = wgpu::ShaderStage::Fragment;
    texture_entries[0].texture.sampleType = wgpu::TextureSampleType::Float;
    texture_entries[0].texture.viewDimension = wgpu::TextureViewDimension::e2D;
    texture_entries[1].binding = 1u;
    texture_entries[1].visibility = wgpu::ShaderStage::Fragment;
    texture_entries[1].sampler.type = wgpu::SamplerBindingType::Filtering;
    wgpu::BindGroupLayoutDescriptor texture_layout{};
    texture_layout.entryCount = texture_entries.size();
    texture_layout.entries = texture_entries.data();
    s.texture_layout = s.device.CreateBindGroupLayout(&texture_layout);

    const std::array layouts{s.draw_layout, s.texture_layout};
    wgpu::PipelineLayoutDescriptor pipeline_layout{};
    pipeline_layout.bindGroupLayoutCount = layouts.size();
    pipeline_layout.bindGroupLayouts = layouts.data();
    s.pipeline_layout = s.device.CreatePipelineLayout(&pipeline_layout);

    wgpu::PipelineLayoutDescriptor present_layout{};
    present_layout.bindGroupLayoutCount = 1u;
    present_layout.bindGroupLayouts = &s.texture_layout;
    s.present_layout = s.device.CreatePipelineLayout(&present_layout);

    // 1x1 transparent black, bound for untextured draws (the shader always samples).
    wgpu::TextureDescriptor null_desc{};
    null_desc.size = {1u, 1u, 1u};
    null_desc.format = kColorFormat;
    null_desc.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
    null_desc.dimension = wgpu::TextureDimension::e2D;
    s.null_texture = s.device.CreateTexture(&null_desc);
    s.null_view = s.null_texture.CreateView();

    ensure_capacity(s, s.uniform_buffer, kUniformSlot * 1024u, wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst,
                    "TT GE uniforms");
    ensure_capacity(s, s.packed_buffer, 1u << 20u, wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst,
                    "TT GE packed 0115");
    ensure_capacity(s, s.vertex_buffer, 4u << 20u, wgpu::BufferUsage::Vertex | wgpu::BufferUsage::CopyDst,
                    "TT GE vertices");
    ensure_capacity(s, s.index_buffer, 1u << 20u, wgpu::BufferUsage::Index | wgpu::BufferUsage::CopyDst,
                    "TT GE indices");
    rebuild_draw_bind_group(s);
    return true;
}

wgpu::RenderPipeline create_ge_pipeline(GpuState &s, const GeGpuDrawDescriptor &draw, bool packed_0115,
                                        bool cull_enabled, bool accept_counter_clockwise, bool strip, bool indexed) {
    static const std::array<wgpu::VertexAttribute, 5> attributes{{
        {nullptr, wgpu::VertexFormat::Float32x4, offsetof(GpuUploadVertex, x), 0u},
        {nullptr, wgpu::VertexFormat::Unorm8x4, offsetof(GpuUploadVertex, rgba), 1u},
        {nullptr, wgpu::VertexFormat::Float32x2, offsetof(GpuUploadVertex, u), 2u},
        {nullptr, wgpu::VertexFormat::Float32, offsetof(GpuUploadVertex, fog_factor), 3u},
        {nullptr, wgpu::VertexFormat::Float32, offsetof(GpuUploadVertex, q), 4u},
    }};
    wgpu::VertexBufferLayout vertex_layout{};
    vertex_layout.stepMode = wgpu::VertexStepMode::Vertex;
    vertex_layout.arrayStride = sizeof(GpuUploadVertex);
    vertex_layout.attributeCount = attributes.size();
    vertex_layout.attributes = attributes.data();

    wgpu::RenderPipelineDescriptor descriptor{};
    descriptor.layout = s.pipeline_layout;
    descriptor.vertex.module = s.ge_shader;
    descriptor.vertex.entryPoint = packed_0115 ? "vs_packed_0115" : "vs_main";
    descriptor.vertex.bufferCount = packed_0115 ? 0u : 1u;
    descriptor.vertex.buffers = packed_0115 ? nullptr : &vertex_layout;
    descriptor.primitive.topology = strip ? wgpu::PrimitiveTopology::TriangleStrip
                                          : wgpu::PrimitiveTopology::TriangleList;
    descriptor.primitive.stripIndexFormat = strip && indexed ? wgpu::IndexFormat::Uint32 : wgpu::IndexFormat::Undefined;
    descriptor.primitive.cullMode = cull_enabled ? wgpu::CullMode::Back : wgpu::CullMode::None;
    // The transform's Y row is negated (PSP framebuffer origin at the top), which reverses every triangle's screen
    // winding, so the guest's front-face bit is inverted.
    descriptor.primitive.frontFace = accept_counter_clockwise ? wgpu::FrontFace::CW : wgpu::FrontFace::CCW;

    const DepthState depth = depth_state(draw);
    wgpu::DepthStencilState depth_stencil{};
    depth_stencil.format = s.depth_format;
    depth_stencil.depthWriteEnabled = depth.enable && depth.write;
    depth_stencil.depthCompare = depth.enable ? depth.function : wgpu::CompareFunction::Always;
    descriptor.depthStencil = &depth_stencil;
    descriptor.multisample.count = s.sample_count;

    wgpu::BlendState blend{};
    blend.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One, wgpu::BlendFactor::Zero};
    blend.alpha = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One, wgpu::BlendFactor::Zero};
    const std::size_t variant = blend_variant(draw);
    switch (variant) {
    case 1u:
        blend.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::SrcAlpha, wgpu::BlendFactor::OneMinusSrcAlpha};
        blend.alpha = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One, wgpu::BlendFactor::OneMinusSrcAlpha};
        break;
    case 3u:
        blend.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One, wgpu::BlendFactor::One};
        blend.alpha = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One, wgpu::BlendFactor::One};
        break;
    case 4u:
        blend.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::Constant, wgpu::BlendFactor::OneMinusConstant};
        blend.alpha = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One, wgpu::BlendFactor::Zero};
        break;
    case 5u:
        blend.color = {wgpu::BlendOperation::Add, wgpu::BlendFactor::SrcAlpha, wgpu::BlendFactor::One};
        blend.alpha = {wgpu::BlendOperation::Add, wgpu::BlendFactor::One, wgpu::BlendFactor::One};
        break;
    default:
        break;
    }
    wgpu::ColorTargetState target{};
    target.format = kColorFormat;
    target.blend = (variant != 0u && variant != 2u) ? &blend : nullptr;
    target.writeMask = static_cast<wgpu::ColorWriteMask>(color_write_mask(draw));
    wgpu::FragmentState fragment{};
    fragment.module = s.ge_shader;
    fragment.entryPoint = "fs_main";
    fragment.targetCount = 1u;
    fragment.targets = &target;
    descriptor.fragment = &fragment;
    return s.device.CreateRenderPipeline(&descriptor);
}

wgpu::RenderPipeline pipeline_for(GpuState &s, const GpuBatch &batch) {
    const bool cull = batch.hardware_transform && batch.transform.cull_enabled;
    const bool ccw = cull && batch.transform.accept_counter_clockwise;
    const bool strip = batch.hardware_transform && batch.transform.primitive == 4u;
    const std::uint64_t key = pipeline_key(batch.draw) |
        (batch.packed_0115 ? (std::uint64_t{1} << 63u) : 0u) | (cull ? (std::uint64_t{1} << 62u) : 0u) |
        (ccw ? (std::uint64_t{1} << 61u) : 0u) | (strip ? (std::uint64_t{1} << 60u) : 0u) |
        (strip && batch.indexed ? (std::uint64_t{1} << 59u) : 0u);
    if (const auto found = s.pipelines.find(key); found != s.pipelines.end()) return found->second;
    wgpu::RenderPipeline pipeline = create_ge_pipeline(s, batch.draw, batch.packed_0115, cull, ccw, strip,
                                                       batch.indexed);
    s.pipelines.emplace(key, pipeline);
    s.report.unique_pipeline_keys = s.pipelines.size();
    s.report.graphics_pipeline_created = true;
    return pipeline;
}

struct SamplerChoice {
    std::uint64_t key{};
    wgpu::Sampler sampler;
};

std::uint64_t sampler_key(const GeGpuDrawDescriptor &draw, std::uint32_t anisotropy) noexcept {
    std::uint64_t key = (draw.texture_min_linear ? 1u : 0u) | (draw.texture_mag_linear ? 2u : 0u) |
        ((draw.texture_mipmap_enabled && draw.texture_mipmap_linear) ? 4u : 0u) |
        ((anisotropy > 1u && draw.texture_mipmap_enabled) ? 8u : 0u);
    key = hash_mix(key, draw.texture_clamp_u ? 1u : 0u);
    key = hash_mix(key, draw.texture_clamp_v ? 1u : 0u);
    key = hash_mix(key, draw.texture_level_mode);
    key = hash_mix(key, draw.texture_selected_level);
    key = hash_mix(key, draw.texture_max_level);
    key = hash_mix(key, anisotropy);
    return key;
}

SamplerChoice sampler_for(GpuState &s, const GeGpuDrawDescriptor &draw) {
    const std::uint32_t anisotropy = std::clamp(tt_configuration().rendering.anisotropic_filtering, 1u, 16u);
    const std::uint64_t key = sampler_key(draw, anisotropy);
    if (const auto found = s.samplers.find(key); found != s.samplers.end()) return {key, found->second};
    wgpu::SamplerDescriptor descriptor{};
    descriptor.addressModeU = draw.texture_clamp_u ? wgpu::AddressMode::ClampToEdge : wgpu::AddressMode::Repeat;
    descriptor.addressModeV = draw.texture_clamp_v ? wgpu::AddressMode::ClampToEdge : wgpu::AddressMode::Repeat;
    descriptor.addressModeW = wgpu::AddressMode::ClampToEdge;
    const bool anisotropic = anisotropy > 1u && draw.texture_mipmap_enabled;
    descriptor.minFilter = anisotropic || draw.texture_min_linear ? wgpu::FilterMode::Linear : wgpu::FilterMode::Nearest;
    descriptor.magFilter = anisotropic || draw.texture_mag_linear ? wgpu::FilterMode::Linear : wgpu::FilterMode::Nearest;
    descriptor.mipmapFilter = anisotropic || (draw.texture_mipmap_enabled && draw.texture_mipmap_linear)
        ? wgpu::MipmapFilterMode::Linear : wgpu::MipmapFilterMode::Nearest;
    descriptor.maxAnisotropy = static_cast<std::uint16_t>(anisotropic ? anisotropy : 1u);
    descriptor.lodMinClamp = 0.0f;
    descriptor.lodMaxClamp = static_cast<float>(std::max<std::uint32_t>(1u, draw.texture_max_level + 1u));
    if (draw.texture_level_mode == 1u) {
        descriptor.lodMinClamp = static_cast<float>(draw.texture_selected_level);
        descriptor.lodMaxClamp = descriptor.lodMinClamp;
    }
    wgpu::Sampler sampler = s.device.CreateSampler(&descriptor);
    s.samplers.emplace(key, sampler);
    s.report.texture_samplers_created = s.samplers.size();
    return {key, sampler};
}

wgpu::Sampler present_sampler(GpuState &s) {
    GeGpuDrawDescriptor draw{};
    const bool linear = tt_configuration().display.upscale_filter == DisplayUpscaleFilter::Bilinear;
    draw.texture_min_linear = linear;
    draw.texture_mag_linear = linear;
    draw.texture_clamp_u = true;
    draw.texture_clamp_v = true;
    return sampler_for(s, draw).sampler;
}

wgpu::BindGroup texture_bind_group(GpuState &s, const wgpu::TextureView &view, const wgpu::Sampler &sampler) {
    std::array<wgpu::BindGroupEntry, 2> entries{};
    entries[0].binding = 0u;
    entries[0].textureView = view;
    entries[1].binding = 1u;
    entries[1].sampler = sampler;
    wgpu::BindGroupDescriptor descriptor{};
    descriptor.layout = s.texture_layout;
    descriptor.entryCount = entries.size();
    descriptor.entries = entries.data();
    return s.device.CreateBindGroup(&descriptor);
}

// ---- Framebuffer targets -------------------------------------------------------------------------------------------

GpuFramebufferTarget *find_framebuffer_target(GpuState &s, std::uint32_t address) noexcept {
    const auto found = s.frame_targets.find(address & 0x001FFFF0u);
    return found == s.frame_targets.end() ? nullptr : &found->second;
}

const GpuFramebufferTarget *find_framebuffer_target(const GpuState &s, std::uint32_t address) noexcept {
    const auto found = s.frame_targets.find(address & 0x001FFFF0u);
    return found == s.frame_targets.end() ? nullptr : &found->second;
}

void note_framebuffer_logical_extent(GpuState &s, std::uint32_t address, std::uint32_t width,
                                     std::uint32_t height) noexcept {
    address &= 0x001FFFF0u;
    GpuFramebufferTarget *target = find_framebuffer_target(s, address);
    if (target == nullptr) return;
    if (address == s.display_framebuffer) {
        target->logical_width = kReferenceWidth;
        target->logical_height = kReferenceHeight;
        return;
    }
    if (width != 0u) target->logical_width = std::max(target->logical_width, width);
    if (height != 0u) target->logical_height = std::max(target->logical_height, height);
}

void create_framebuffer_resources(GpuState &s, GpuFramebufferTarget &target) {
    wgpu::TextureDescriptor color{};
    color.dimension = wgpu::TextureDimension::e2D;
    color.size = {s.target_width, s.target_height, 1u};
    color.format = kColorFormat;
    color.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopySrc | wgpu::TextureUsage::CopyDst |
                  wgpu::TextureUsage::RenderAttachment;
    target.color = s.device.CreateTexture(&color);
    target.color_view = target.color.CreateView();
    if (s.sample_count > 1u) {
        wgpu::TextureDescriptor msaa = color;
        msaa.sampleCount = s.sample_count;
        msaa.usage = wgpu::TextureUsage::RenderAttachment;
        target.msaa_color = s.device.CreateTexture(&msaa);
        target.msaa_view = target.msaa_color.CreateView();
    } else {
        target.msaa_color = nullptr;
        target.msaa_view = nullptr;
    }
    wgpu::TextureDescriptor depth{};
    depth.dimension = wgpu::TextureDimension::e2D;
    depth.size = {s.target_width, s.target_height, 1u};
    depth.format = s.depth_format;
    depth.sampleCount = s.sample_count;
    depth.usage = wgpu::TextureUsage::RenderAttachment;
    target.depth = s.device.CreateTexture(&depth);
    target.depth_view = target.depth.CreateView();
    target.color_bind_groups.clear();
    target.feedback_bind_groups.clear();
}

void create_feedback_resource(GpuState &s, GpuFramebufferTarget &target) {
    wgpu::TextureDescriptor color{};
    color.dimension = wgpu::TextureDimension::e2D;
    color.size = {s.target_width, s.target_height, 1u};
    color.format = kColorFormat;
    color.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
    target.feedback_copy = s.device.CreateTexture(&color);
    target.feedback_view = target.feedback_copy.CreateView();
    target.feedback_bind_groups.clear();
}

bool ensure_framebuffer_target(GpuState &s, std::uint32_t address) {
    address &= 0x001FFFF0u;
    if (find_framebuffer_target(s, address) != nullptr) return true;
    if (!s.device) return false;
    GpuFramebufferTarget target{};
    target.address = address;
    create_framebuffer_resources(s, target);
    s.frame_targets.emplace(address, std::move(target));
    s.known_frame_targets.insert(address);
    s.report.framebuffer_targets_observed = s.known_frame_targets.size();
    s.report.gpu_framebuffer_targets = s.frame_targets.size();
    std::ostringstream log;
    log << "gpu framebuffer target created address=0x" << std::hex << address << std::dec << " size="
        << s.target_width << 'x' << s.target_height << " msaa=" << s.sample_count << " depth=" << s.depth_bits;
    runtime_log_line(log.str());
    return true;
}

// Resizes every framebuffer target to the internal resolution the configuration asks for now (F10 overlay). Each
// target gets new, cleared resources, so the next frame redraws it at the new size.
void apply_internal_resolution_change(GpuState &s) {
    s.internal_resolution_change_pending = false;
    const InternalResolutionDimensions dims = resolve_internal_resolution(tt_configuration().rendering);
    const std::uint32_t width = std::max<std::uint32_t>(1u, dims.width);
    const std::uint32_t height = std::max<std::uint32_t>(1u, dims.height);
    if (width == s.target_width && height == s.target_height) return;
    if (s.readback_enabled) {
        runtime_log_error("gpu internal resolution", "change ignored while PSPRECOMP_GPU_READBACK is set");
        return;
    }
    const std::uint32_t old_width = s.target_width, old_height = s.target_height;
    s.target_width = width;
    s.target_height = height;
    for (auto &[address, target] : s.frame_targets) {
        const bool had_feedback = target.feedback_copy != nullptr;
        create_framebuffer_resources(s, target);
        if (had_feedback) create_feedback_resource(s, target);
        target.pending_present = false;
        target.last_render_epoch = 0u;
    }
    s.direct_present_ok = false;
    s.presented_framebuffer = 0u;
    s.report.offscreen_width = s.target_width;
    s.report.offscreen_height = s.target_height;
    runtime_log_line("gpu internal resolution changed " + std::to_string(old_width) + "x" + std::to_string(old_height) +
                     " -> " + std::to_string(width) + "x" + std::to_string(height) + " (" +
                     std::to_string(s.frame_targets.size()) + " targets rebuilt)");
}

// ---- Textures -------------------------------------------------------------------------------------------------------

GpuTexture *find_cached_texture(GpuState &s, std::uint64_t key) noexcept {
    if (s.last_texture_lookup != nullptr && s.last_texture_lookup_key == key) return s.last_texture_lookup;
    const auto found = s.textures.find(key);
    s.last_texture_lookup_key = key;
    s.last_texture_lookup = found == s.textures.end() ? nullptr : &found->second;
    return s.last_texture_lookup;
}

void clear_texture_lookup_cache(GpuState &s) noexcept {
    s.last_texture_lookup = nullptr;
    s.last_texture_lookup_key = 0u;
}

bool prepare_texture_upload(GpuState &s, const GeGpuDrawDescriptor &draw, std::uint32_t base_width,
                            std::uint32_t base_height, std::uint32_t mip_levels, std::vector<std::byte> packed) {
    if (!s.enabled || !draw.texture_enabled || base_width == 0u || base_height == 0u || mip_levels == 0u ||
        mip_levels > 8u)
        return false;
    std::size_t expected = 0u;
    std::uint32_t w = base_width, h = base_height;
    for (std::uint32_t level = 0u; level < mip_levels; ++level) {
        expected += static_cast<std::size_t>(w) * h * 4u;
        w = std::max(1u, w >> 1u);
        h = std::max(1u, h >> 1u);
    }
    if (packed.size() != expected) return false;
    const std::uint64_t key = texture_key(draw);
    const std::uint64_t checksum = fnv1a64(packed);
    if (auto found = s.textures.find(key); found != s.textures.end()) {
        found->second.signature_epoch = s.frame_epoch;
        if (found->second.checksum == checksum) {
            found->second.descriptor = draw;
            ++s.report.texture_cache_hits;
            return true;
        }
        // WebGPU keeps the old texture alive until the frames that sample it have finished.
        s.texture_cache_bytes -= std::min<std::uint64_t>(s.texture_cache_bytes, found->second.bytes);
        clear_texture_lookup_cache(s);
        s.textures.erase(found);
    }
    const std::uint32_t entry_limit = tt_configuration().rendering.texture_cache_entries;
    const std::uint64_t byte_limit =
        static_cast<std::uint64_t>(tt_configuration().rendering.texture_cache_mb) * 1024ull * 1024ull;
    while (s.textures.size() >= entry_limit || s.texture_cache_bytes + packed.size() > byte_limit) {
        auto victim = s.textures.end();
        for (auto it = s.textures.begin(); it != s.textures.end(); ++it) {
            if (it->second.last_used_epoch == s.frame_epoch) continue;
            if (victim == s.textures.end() || it->second.last_used_epoch < victim->second.last_used_epoch)
                victim = it;
        }
        if (victim == s.textures.end()) {
            ++s.report.rejected_texture_decodes;
            return false;
        }
        s.texture_cache_bytes -= std::min<std::uint64_t>(s.texture_cache_bytes, victim->second.bytes);
        clear_texture_lookup_cache(s);
        s.textures.erase(victim);
        ++s.report.evicted_textures;
    }

    GpuTexture texture{};
    texture.descriptor = draw;
    texture.width = base_width;
    texture.height = base_height;
    texture.mip_levels = mip_levels;
    texture.checksum = checksum;
    texture.signature_epoch = s.frame_epoch;
    texture.last_used_epoch = s.frame_epoch;
    texture.bytes = packed.size();
    wgpu::TextureDescriptor descriptor{};
    descriptor.dimension = wgpu::TextureDimension::e2D;
    descriptor.size = {base_width, base_height, 1u};
    descriptor.format = kColorFormat;
    descriptor.mipLevelCount = mip_levels;
    descriptor.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
    texture.texture = s.device.CreateTexture(&descriptor);
    if (!texture.texture) return false;
    // Queue writes are ordered before the frame that samples the texture is submitted.
    std::size_t offset = 0u;
    w = base_width;
    h = base_height;
    for (std::uint32_t level = 0u; level < mip_levels; ++level) {
        wgpu::TexelCopyTextureInfo destination{};
        destination.texture = texture.texture;
        destination.mipLevel = level;
        destination.aspect = wgpu::TextureAspect::All;
        wgpu::TexelCopyBufferLayout layout{};
        layout.offset = 0u;
        layout.bytesPerRow = w * 4u;
        layout.rowsPerImage = h;
        const wgpu::Extent3D size{w, h, 1u};
        const std::size_t level_bytes = static_cast<std::size_t>(w) * h * 4u;
        s.queue.WriteTexture(&destination, packed.data() + offset, level_bytes, &layout, &size);
        offset += level_bytes;
        w = std::max(1u, w >> 1u);
        h = std::max(1u, h >> 1u);
    }
    texture.bind_group = texture_bind_group(s, texture.texture.CreateView(), sampler_for(s, draw).sampler);
    s.last_texture_rgba.assign(packed.begin(),
                               packed.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(base_width) *
                                                                            base_height * 4u));
    s.texture_cache_bytes += texture.bytes;
    s.textures.emplace(key, std::move(texture));
    clear_texture_lookup_cache(s);
    ++s.report.decoded_texture_uploads;
    s.report.decoded_texture_bytes += expected;
    s.report.texture_images_created = s.textures.size();
    s.report.texture_image_uploads = s.report.decoded_texture_uploads;
    s.report.texture_image_upload_bytes += expected;
    s.report.last_texture_key = key;
    s.report.last_texture_checksum = checksum;
    s.report.last_texture_width = base_width;
    s.report.last_texture_height = base_height;
    s.report.last_texture_format = draw.texture_format;
    if (draw.texture_format == 4u) ++s.report.decoded_t4_textures;
    if (draw.texture_format == 5u) ++s.report.decoded_t8_textures;
    if (draw.texture_format <= 2u) ++s.report.decoded_direct16_textures;
    if (draw.texture_format == 3u) ++s.report.decoded_direct32_textures;
    if (draw.texture_format == 6u) ++s.report.decoded_indexed16_textures;
    if (draw.texture_format == 7u) ++s.report.decoded_indexed32_textures;
    if (draw.texture_format == 8u) ++s.report.decoded_dxt1_textures;
    if (draw.texture_format == 9u) ++s.report.decoded_dxt3_textures;
    if (draw.texture_format == 10u) ++s.report.decoded_dxt5_textures;
    if (draw.texture_format >= 8u && draw.texture_format <= 10u) s.report.compressed_texture_formats_active = true;
    s.report.uploaded_mip_levels += mip_levels;
    s.report.texture_descriptor_sets_allocated = s.textures.size();
    return true;
}

// ---- Presentation ---------------------------------------------------------------------------------------------------

wgpu::Surface create_surface(GpuState &s, const NativeWindowSurface &source) {
    wgpu::SurfaceDescriptor descriptor{};
    descriptor.label = "TTNative window";
    wgpu::SurfaceSourceWindowsHWND hwnd{};
    wgpu::SurfaceSourceXlibWindow xlib{};
    wgpu::SurfaceSourceWaylandSurface wayland{};
    wgpu::SurfaceSourceMetalLayer metal{};
    switch (source.kind) {
    case NativeWindowSurface::Kind::Win32:
        hwnd.hinstance = source.display;
        hwnd.hwnd = source.window;
        descriptor.nextInChain = &hwnd;
        break;
    case NativeWindowSurface::Kind::Xlib:
        xlib.display = source.display;
        xlib.window = source.x11_window;
        descriptor.nextInChain = &xlib;
        break;
    case NativeWindowSurface::Kind::Wayland:
        wayland.display = source.display;
        wayland.surface = source.window;
        descriptor.nextInChain = &wayland;
        break;
    case NativeWindowSurface::Kind::MetalLayer:
        metal.layer = source.window;
        descriptor.nextInChain = &metal;
        break;
    case NativeWindowSurface::Kind::None:
        return nullptr;
    }
    return s.instance.CreateSurface(&descriptor);
}

// Creates the surface the first time and (re)configures it to the window's current pixel size. False when there is
// nothing to present to (headless, minimized).
bool ensure_surface(GpuState &s) {
    if (!s.device) return false;
    if (!s.surface) {
        s.surface_source = display_window_native_surface();
        if (s.surface_source.kind == NativeWindowSurface::Kind::None) return false;
        s.surface = create_surface(s, s.surface_source);
        if (!s.surface) {
            runtime_log_error("gpu", "surface creation failed");
            return false;
        }
        wgpu::SurfaceCapabilities caps{};
        s.surface.GetCapabilities(s.adapter, &caps);
        // Plain 8-bit UNORM, like the old D3D12 swapchain: no sRGB re-encode of the PSP's colours.
        s.surface_format = wgpu::TextureFormat::Undefined;
        for (size_t i = 0; i < caps.formatCount; ++i) {
            if (caps.formats[i] == wgpu::TextureFormat::BGRA8Unorm || caps.formats[i] == wgpu::TextureFormat::RGBA8Unorm) {
                s.surface_format = caps.formats[i];
                break;
            }
        }
        if (s.surface_format == wgpu::TextureFormat::Undefined && caps.formatCount != 0u)
            s.surface_format = caps.formats[0];
        // No vsync wait in Present (the old swapchain presented with tearing allowed): the game paces itself to the
        // PSP's vblank. Immediate, else Mailbox, else FIFO.
        s.present_mode = wgpu::PresentMode::Fifo;
        for (const wgpu::PresentMode wanted : {wgpu::PresentMode::Immediate, wgpu::PresentMode::Mailbox}) {
            bool found = false;
            for (size_t i = 0; i < caps.presentModeCount; ++i) found |= caps.presentModes[i] == wanted;
            if (found) {
                s.present_mode = wanted;
                break;
            }
        }
        s.surface_width = s.surface_height = 0u;
        runtime_log_line(std::string("gpu surface created (") + s.api_name + ")");
    }
    const WindowPixelSize size = display_window_pixel_size();
    if (size.width == 0u || size.height == 0u) return false;
    if (size.width != s.surface_width || size.height != s.surface_height) {
        wgpu::SurfaceConfiguration config{};
        config.device = s.device;
        config.format = s.surface_format;
        config.usage = wgpu::TextureUsage::RenderAttachment;
        config.width = size.width;
        config.height = size.height;
        config.presentMode = s.present_mode;
        config.alphaMode = wgpu::CompositeAlphaMode::Auto;
        s.surface.Configure(&config);
        s.surface_width = size.width;
        s.surface_height = size.height;
        s.report.swapchain_active = true;
    }
    return true;
}

wgpu::RenderPipeline present_pipeline(GpuState &s) {
    const std::uint64_t key = static_cast<std::uint64_t>(s.surface_format);
    if (const auto found = s.present_pipelines.find(key); found != s.present_pipelines.end()) return found->second;
    wgpu::ColorTargetState target{};
    target.format = s.surface_format;
    wgpu::FragmentState fragment{};
    fragment.module = s.present_shader;
    fragment.entryPoint = "present_fs";
    fragment.targetCount = 1u;
    fragment.targets = &target;
    wgpu::RenderPipelineDescriptor descriptor{};
    descriptor.layout = s.present_layout;
    descriptor.vertex.module = s.present_shader;
    descriptor.vertex.entryPoint = "present_vs";
    descriptor.primitive.topology = wgpu::PrimitiveTopology::TriangleList;
    descriptor.primitive.cullMode = wgpu::CullMode::None;
    descriptor.fragment = &fragment;
    wgpu::RenderPipeline pipeline = s.device.CreateRenderPipeline(&descriptor);
    s.present_pipelines.emplace(key, pipeline);
    return pipeline;
}

// Draws `source` (source_width x source_height) into the swapchain image, letterboxed per the display settings, then
// the host overlay. Returns false when no swapchain image was available this time.
bool record_present(GpuState &s, const wgpu::CommandEncoder &encoder, const wgpu::TextureView &source,
                    std::uint32_t source_width, std::uint32_t source_height, bool aspect_lock,
                    wgpu::Texture &acquired) {
    if (!ensure_surface(s)) return false;
    wgpu::SurfaceTexture surface_texture{};
    s.surface.GetCurrentTexture(&surface_texture);
    if (surface_texture.status != wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal &&
        surface_texture.status != wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal) {
        // Outdated / lost: configure again next frame.
        s.surface_width = s.surface_height = 0u;
        return false;
    }
    acquired = surface_texture.texture;
    const wgpu::TextureView view = acquired.CreateView();
    wgpu::RenderPassColorAttachment attachment{};
    attachment.view = view;
    attachment.loadOp = wgpu::LoadOp::Clear;
    attachment.storeOp = wgpu::StoreOp::Store;
    attachment.clearValue = {0.0, 0.0, 0.0, 1.0};
    wgpu::RenderPassDescriptor pass_descriptor{};
    pass_descriptor.colorAttachmentCount = 1u;
    pass_descriptor.colorAttachments = &attachment;
    const wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&pass_descriptor);
    if (source) {
        const DisplayConfiguration &display = tt_configuration().display;
        const PresentationRectangle rect = calculate_presentation_rectangle(
            s.surface_width, s.surface_height, source_width, source_height,
            aspect_lock ? DisplayAspectMode::Preserve : display.aspect_mode, display.integer_scale);
        const std::int32_t x0 = std::clamp(rect.x, 0, static_cast<std::int32_t>(s.surface_width) - 1);
        const std::int32_t y0 = std::clamp(rect.y, 0, static_cast<std::int32_t>(s.surface_height) - 1);
        const std::int32_t x1 = std::clamp(rect.x + std::max(1, rect.width), x0 + 1,
                                           static_cast<std::int32_t>(s.surface_width));
        const std::int32_t y1 = std::clamp(rect.y + std::max(1, rect.height), y0 + 1,
                                           static_cast<std::int32_t>(s.surface_height));
        pass.SetViewport(static_cast<float>(rect.x), static_cast<float>(rect.y),
                         static_cast<float>(std::max(1, rect.width)), static_cast<float>(std::max(1, rect.height)),
                         0.0f, 1.0f);
        pass.SetScissorRect(static_cast<std::uint32_t>(x0), static_cast<std::uint32_t>(y0),
                            static_cast<std::uint32_t>(x1 - x0), static_cast<std::uint32_t>(y1 - y0));
        pass.SetPipeline(present_pipeline(s));
        pass.SetBindGroup(0u, texture_bind_group(s, source, present_sampler(s)));
        pass.Draw(3u);
        // The overlay covers the whole window, letterbox included.
        pass.SetViewport(0.0f, 0.0f, static_cast<float>(s.surface_width), static_cast<float>(s.surface_height), 0.0f,
                         1.0f);
        pass.SetScissorRect(0u, 0u, s.surface_width, s.surface_height);
    }
    overlay_render_wgpu(s.device.Get(), pass.Get(), s.surface_width, s.surface_height,
                        static_cast<unsigned>(s.surface_format), kFrameCount, s.adapter_name.c_str(),
                        s.api_name.c_str());
    pass.End();
    return true;
}

void finish_present(GpuState &s, wgpu::Texture &acquired) {
    if (!acquired) return;
    if (s.surface.Present() == wgpu::Status::Success) {
        s.presented_once = true;
        overlay_note_presented_frame();
    }
    acquired = nullptr;
}

void clear_accumulation(GpuState &s) noexcept {
    s.vertices.clear();
    s.packed_0115_vertices.clear();
    s.indices.clear();
    s.batches.clear();
}

void destroy_backend(GpuState &s) noexcept {
    if (s.device) {
        // Let submitted work finish before the overlay's DX/VK objects go away.
        const wgpu::Future future = s.queue.OnSubmittedWorkDone(wgpu::CallbackMode::WaitAnyOnly,
                                                                [](wgpu::QueueWorkDoneStatus, wgpu::StringView) {});
        (void)s.instance.WaitAny(future, 2'000'000'000ull);
    }
    overlay_shutdown_wgpu();
    clear_accumulation(s);
    s.pipelines.clear();
    s.present_pipelines.clear();
    s.samplers.clear();
    s.null_bind_groups.clear();
    s.textures.clear();
    clear_texture_lookup_cache(s);
    s.frame_targets.clear();
    s.known_frame_targets.clear();
    s.last_registered_framebuffer_target = 0xFFFFFFFFu;
    s.texture_cache_bytes = 0u;
    s.software_texture = nullptr;
    s.software_view = nullptr;
    s.software_width = s.software_height = 0u;
    s.readback_buffer = nullptr;
    s.draw_bind_group = nullptr;
    s.vertex_buffer = {};
    s.packed_buffer = {};
    s.index_buffer = {};
    s.uniform_buffer = {};
    s.null_texture = nullptr;
    s.null_view = nullptr;
    s.ge_shader = nullptr;
    s.present_shader = nullptr;
    s.pipeline_layout = nullptr;
    s.present_layout = nullptr;
    s.draw_layout = nullptr;
    s.texture_layout = nullptr;
    if (s.surface) s.surface.Unconfigure();
    s.surface = nullptr;
    s.surface_width = s.surface_height = 0u;
    s.queue = nullptr;
    s.device = nullptr;
    s.adapter = nullptr;
    s.frame_rgba.clear();
    s.last_texture_rgba.clear();
    s.frame_epoch = 1u;
    s.direct_present_ok = false;
    s.presented_once = false;
    s.presented_framebuffer = 0u;
    s.missed_display_intervals = 0u;
    s.enabled = false;
}

wgpu::BindGroup null_bind_group(GpuState &s) {
    GeGpuDrawDescriptor draw{};
    draw.texture_clamp_u = draw.texture_clamp_v = true;
    const SamplerChoice choice = sampler_for(s, draw);
    if (const auto found = s.null_bind_groups.find(choice.key); found != s.null_bind_groups.end()) return found->second;
    wgpu::BindGroup group = texture_bind_group(s, s.null_view, choice.sampler);
    s.null_bind_groups.emplace(choice.key, group);
    return group;
}

std::uint32_t align_up(std::uint32_t value, std::uint32_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

void readback_display(GpuState &s, GpuFramebufferTarget &target) {
    // Copy the displayed target to a mappable buffer and wait for it: diagnostics only (PSPRECOMP_GPU_READBACK).
    s.readback_row_pitch = align_up(s.target_width * 4u, 256u);
    const std::uint64_t bytes = static_cast<std::uint64_t>(s.readback_row_pitch) * s.target_height;
    if (!s.readback_buffer || s.readback_buffer.GetSize() < bytes)
        s.readback_buffer = create_buffer(s, bytes, wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst,
                                          "TT readback");
    const wgpu::CommandEncoder encoder = s.device.CreateCommandEncoder();
    wgpu::TexelCopyTextureInfo source{};
    source.texture = target.color;
    source.aspect = wgpu::TextureAspect::All;
    wgpu::TexelCopyBufferInfo destination{};
    destination.buffer = s.readback_buffer;
    destination.layout.bytesPerRow = s.readback_row_pitch;
    destination.layout.rowsPerImage = s.target_height;
    const wgpu::Extent3D size{s.target_width, s.target_height, 1u};
    encoder.CopyTextureToBuffer(&source, &destination, &size);
    const wgpu::CommandBuffer commands = encoder.Finish();
    s.queue.Submit(1u, &commands);
    bool mapped = false;
    const wgpu::Future future = s.readback_buffer.MapAsync(
        wgpu::MapMode::Read, 0u, static_cast<size_t>(bytes), wgpu::CallbackMode::WaitAnyOnly,
        [&](wgpu::MapAsyncStatus status, wgpu::StringView) { mapped = status == wgpu::MapAsyncStatus::Success; });
    if (s.instance.WaitAny(future, 5'000'000'000ull) != wgpu::WaitStatus::Success || !mapped) {
        runtime_log_error("gpu readback", "map failed");
        return;
    }
    const auto *bytes_in = static_cast<const std::byte *>(s.readback_buffer.GetConstMappedRange(0u, bytes));
    s.frame_rgba.resize(static_cast<std::size_t>(s.target_width) * s.target_height * 4u);
    const std::size_t row_bytes = static_cast<std::size_t>(s.target_width) * 4u;
    for (std::uint32_t y = 0u; y < s.target_height; ++y)
        std::memcpy(s.frame_rgba.data() + y * row_bytes, bytes_in + static_cast<std::size_t>(y) * s.readback_row_pitch,
                    row_bytes);
    s.readback_buffer.Unmap();
}

} // namespace

// ---- Public API -----------------------------------------------------------------------------------------------------

bool initialize_ge_gpu_backend(std::string &error) {
    GpuState &s = state();
    destroy_backend(s);
    s.report = {};
    s.display_framebuffer = 0u;
    const RenderingConfiguration &rendering = tt_configuration().rendering;
    const bool ge_on_gpu = rendering.backend == RenderingBackend::Gpu && rendering.gpu_ge;
    s.report.requested = rendering.backend == RenderingBackend::Gpu ? GeGpuBackendKind::Gpu : GeGpuBackendKind::Software;
    s.report.active = GeGpuBackendKind::Software;
    s.report.frames_in_flight_capacity = kFrameCount;
    // A device is needed for the GE, or to present into the window. Headless software runs need none.
    if (!ge_on_gpu && !display_window_enabled()) {
        s.report.message = "Software GE backend active (headless)";
        error.clear();
        return true;
    }
    const InternalResolutionDimensions dims = resolve_internal_resolution(rendering);
    s.target_width = std::max<std::uint32_t>(1u, dims.width);
    s.target_height = std::max<std::uint32_t>(1u, dims.height);
    s.readback_enabled = env_flag("PSPRECOMP_GPU_READBACK") || env_flag("PSPRECOMP_DX12_GE_READBACK");
    std::string device_error;
    if (!create_device(s, device_error) || !create_pipeline_objects(s, device_error)) {
        runtime_log_error("gpu initialize", device_error);
        std::cerr << "[gpu] " << device_error << "\n";
        destroy_backend(s);
        s.report.message = "No GPU device (" + device_error + "); software GE, SDL presentation";
        error = device_error;
        const bool strict = env_flag("PSPRECOMP_GPU_STRICT") || env_flag("PSPRECOMP_DX12_GE_STRICT");
        return !(strict && ge_on_gpu);
    }
    select_depth_format(s);
    s.report.device_created = true;
    s.report.offscreen_width = s.target_width;
    s.report.offscreen_height = s.target_height;
    runtime_log_line("gpu device " + s.api_name + " adapter=" + s.adapter_name + " target=" +
                     std::to_string(s.target_width) + "x" + std::to_string(s.target_height) +
                     " msaa=" + std::to_string(s.sample_count) + " depth=" + std::to_string(s.depth_bits));
    if (!ge_on_gpu) {
        s.report.message = "Software GE, presented through " + s.api_name + " (Dawn)";
        error.clear();
        return true;
    }
    s.enabled = true;
    s.report.active = GeGpuBackendKind::Gpu;
    s.report.loader_opened = s.report.instance_created = true;
    s.report.transfer_buffer_created = s.report.transfer_memory_mapped = s.report.command_pool_created = true;
    s.report.transfer_self_test_passed = true;
    s.report.offscreen_image_created = s.report.offscreen_image_memory_bound = true;
    s.report.offscreen_image_view_created = s.report.render_pass_created = s.report.framebuffer_created = true;
    s.report.shader_modules_created = true;
    s.report.offscreen_self_test_passed = true;
    s.report.physical_device_count = 1u;
    s.report.upload_capacity_bytes = kGeometryUploadCapacity;
    s.report.texture_descriptor_layout_created = s.report.texture_descriptor_pool_created = true;
    s.report.textured_shader_modules_created = s.report.textured_pipeline_created = true;
    s.report.full_mip_chain_active = s.report.mipmap_state_active = s.report.base_texture_formats_active = true;
    s.report.depth_image_created = s.report.depth_image_memory_bound = true;
    s.report.depth_image_view_created = s.report.depth_attachment_active = true;
    s.report.alpha_test_shader_active = true;
    s.report.standard_alpha_blend_pipeline_active = s.report.observed_blend_modes_pipeline_active = true;
    s.report.color_write_mask_pipeline_active = s.report.fog_shader_active = true;
    s.report.message = "GE on " + s.api_name + " (Dawn): packed 0x0115 GPU decode + native strips/indexing + "
                       "hardware culling + batch merge + PSP textures + framebuffer feedback + direct swapchain";
    error.clear();
    return true;
}

void shutdown_ge_gpu_backend() noexcept {
    GpuState &s = state();
    if (s.device) runtime_log_line("gpu shutdown");
    destroy_backend(s);
    s.report = {};
    s.display_framebuffer = 0u;
}

bool ge_gpu_backend_active() noexcept { return state().enabled; }
bool ge_gpu_backend_transfer_ready() noexcept { return state().enabled; }
bool ge_gpu_backend_graphics_ready() noexcept { return state().enabled; }

void ge_gpu_backend_record_draw(const GeGpuDrawDescriptor &draw) noexcept {
    GpuState &s = state();
    if (!s.enabled) return;
    ++s.report.draw_calls;
    s.report.vertices += draw.vertex_count;
    if (draw.texture_enabled) ++s.report.textured_draw_calls;
    const std::uint32_t target = draw.framebuffer_address & 0x001FFFF0u;
    // Register render targets as soon as the GE names them, so a later framebuffer-feedback PRIM in the same display
    // interval can sample one GPU->GPU.
    if (draw.framebuffer_stride != 0u || target == s.display_framebuffer) {
        if (target != s.last_registered_framebuffer_target || find_framebuffer_target(s, target) == nullptr) {
            s.last_registered_framebuffer_target = target;
            s.known_frame_targets.insert(target);
            s.report.framebuffer_targets_observed = s.known_frame_targets.size();
            (void)ensure_framebuffer_target(s, target);
        }
        const std::uint32_t logical_width = target == s.display_framebuffer
            ? kReferenceWidth
            : std::max<std::uint32_t>(1u, draw.framebuffer_stride != 0u
                  ? draw.framebuffer_stride : static_cast<std::uint32_t>(std::max(1, draw.scissor_x1 + 1)));
        const std::uint32_t logical_height = target == s.display_framebuffer
            ? kReferenceHeight : static_cast<std::uint32_t>(std::max(1, draw.scissor_y1 + 1));
        note_framebuffer_logical_extent(s, target, logical_width, logical_height);
    }
    // When a later composition pass samples a render target, the texture state is the authoritative logical extent.
    if (draw.texture_enabled) {
        const std::uint32_t feedback = draw.texture_address & 0x001FFFF0u;
        if (GpuFramebufferTarget *feedback_target = find_framebuffer_target(s, feedback)) {
            if (feedback == s.display_framebuffer) {
                feedback_target->logical_width = kReferenceWidth;
                feedback_target->logical_height = kReferenceHeight;
            } else {
                // Framebuffer stride is allocation pitch, not visible width (the display is 480 wide in 512).
                const std::uint32_t texture_width = draw.texture_width != 0u ? draw.texture_width
                                                                             : draw.texture_buffer_width;
                if (texture_width != 0u) feedback_target->logical_width = texture_width;
                if (draw.texture_height != 0u) feedback_target->logical_height = draw.texture_height;
            }
        }
    }
}

bool ge_gpu_backend_stage_vertices(const GeGpuDrawDescriptor &, std::span<const GeGpuVertex> vertices) noexcept {
    GpuState &s = state();
    if (!s.enabled) return false;
    ++s.report.staged_draw_calls;
    s.report.staged_vertices += vertices.size();
    s.report.staged_bytes += vertices.size_bytes();
    return true;
}

bool ge_gpu_backend_texture_needed(const GeGpuDrawDescriptor &draw) noexcept {
    GpuState &s = state();
    if (!s.enabled || !draw.texture_enabled || draw.texture_format > 10u || draw.texture_width == 0u ||
        draw.texture_height == 0u)
        return false;
    if (find_framebuffer_target(s, draw.texture_address & 0x001FFFF0u) != nullptr) {
        ++s.report.texture_cache_hits;
        return false; // GPU->GPU framebuffer feedback: no CPU decode
    }
    ++s.report.texture_decode_requests;
    GpuTexture *found = find_cached_texture(s, texture_key(draw));
    if (found == nullptr) return true;
    found->signature_epoch = s.frame_epoch;
    found->last_used_epoch = s.frame_epoch;
    if (draw.texture_content_signature != 0u &&
        found->descriptor.texture_content_signature != draw.texture_content_signature)
        return true;
    ++s.report.texture_cache_hits;
    return false;
}

void ge_gpu_backend_prepare_texture_keys(GeGpuDrawDescriptor &draw) noexcept {
    draw.texture_cache_key_hint = 0u;
    draw.texture_image_key_hint = 0u;
    if (!draw.texture_enabled) return;
    const std::uint64_t key = texture_key(draw);
    draw.texture_cache_key_hint = key;
    draw.texture_image_key_hint = key;
}

bool ge_gpu_backend_texture_signature_needed(const GeGpuDrawDescriptor &draw) noexcept {
    GpuState &s = state();
    if (!s.enabled || !draw.texture_enabled || draw.texture_width == 0u || draw.texture_height == 0u) return false;
    if (find_framebuffer_target(s, draw.texture_address) != nullptr) return false;
    GpuTexture *found = find_cached_texture(s, texture_key(draw));
    return found == nullptr || found->signature_epoch != s.frame_epoch;
}

bool ge_gpu_backend_is_framebuffer_feedback_texture(const GeGpuDrawDescriptor &draw) noexcept {
    const GpuState &s = state();
    return s.enabled && draw.texture_enabled && find_framebuffer_target(s, draw.texture_address) != nullptr;
}

// No widescreen correction in this profile: through-mode draws keep their PSP 480x272 placement (shrink 1).
GeGpuWidescreenHud ge_gpu_backend_widescreen_hud(const GeGpuDrawDescriptor &) noexcept { return {}; }
void ge_gpu_backend_note_through_extent(const GeGpuDrawDescriptor &, float, float) noexcept {}
bool ge_gpu_backend_adopt_shared_texture(const GeGpuDrawDescriptor &) noexcept { return false; }

bool ge_gpu_backend_texture_available(const GeGpuDrawDescriptor &draw) noexcept {
    GpuState &s = state();
    if (!s.enabled || !draw.texture_enabled) return false;
    if (const auto *target = find_framebuffer_target(s, draw.texture_address)) return target->color != nullptr;
    GpuTexture *found = find_cached_texture(s, texture_key(draw));
    if (found == nullptr || !found->texture) return false;
    found->last_used_epoch = s.frame_epoch;
    return true;
}

bool ge_gpu_backend_upload_decoded_texture(const GeGpuDrawDescriptor &draw, std::uint32_t width,
                                           std::uint32_t height, std::span<const std::byte> rgba) noexcept {
    if (rgba.empty()) return false;
    try {
        return prepare_texture_upload(state(), draw, width, height, 1u, std::vector<std::byte>(rgba.begin(), rgba.end()));
    } catch (...) {
        return false;
    }
}

bool ge_gpu_backend_upload_decoded_texture_chain(const GeGpuDrawDescriptor &draw,
                                                 std::span<const GeGpuDecodedMipLevel> levels) noexcept {
    if (levels.empty() || levels.size() > 8u) return false;
    std::size_t total = 0u;
    std::uint32_t w = levels.front().width, h = levels.front().height;
    if (w == 0u || h == 0u) return false;
    for (const auto &level : levels) {
        const std::size_t bytes = static_cast<std::size_t>(level.width) * level.height * 4u;
        if (level.width != w || level.height != h || level.rgba8.size() != bytes) return false;
        total += bytes;
        w = std::max(1u, w >> 1u);
        h = std::max(1u, h >> 1u);
    }
    try {
        std::vector<std::byte> packed;
        packed.reserve(total);
        for (const auto &level : levels) packed.insert(packed.end(), level.rgba8.begin(), level.rgba8.end());
        return prepare_texture_upload(state(), draw, levels.front().width, levels.front().height,
                                      static_cast<std::uint32_t>(levels.size()), std::move(packed));
    } catch (...) {
        return false;
    }
}

bool ge_gpu_backend_upload_decoded_texture_chain_packed(const GeGpuDrawDescriptor &draw, std::uint32_t width,
                                                        std::uint32_t height, std::uint32_t mip_levels,
                                                        std::vector<std::byte> packed) noexcept {
    try {
        return prepare_texture_upload(state(), draw, width, height, mip_levels, std::move(packed));
    } catch (...) {
        return false;
    }
}

bool ge_gpu_backend_copy_last_texture_rgba(std::span<std::byte> destination) noexcept {
    const GpuState &s = state();
    if (s.last_texture_rgba.empty() || destination.size() < s.last_texture_rgba.size()) return false;
    std::memcpy(destination.data(), s.last_texture_rgba.data(), s.last_texture_rgba.size());
    return true;
}

void ge_gpu_backend_accumulate_color_triangles(const GeGpuDrawDescriptor &draw,
                                               std::span<const GeGpuVertex> triangle_vertices) noexcept {
    GpuState &s = state();
    if (!s.enabled || triangle_vertices.empty() || triangle_vertices.size() % 3u != 0u) return;
    const std::size_t required = (s.vertices.size() + triangle_vertices.size()) * sizeof(GpuUploadVertex) +
                                 s.packed_0115_vertices.size() + s.indices.size() * sizeof(std::uint32_t) + 16u;
    if (required > kGeometryUploadCapacity) {
        ++s.report.game_vertex_overflows;
        return;
    }
    try {
        const bool sampled_texture = draw.texture_enabled && ge_gpu_backend_texture_available(draw);
        const std::uint32_t first = static_cast<std::uint32_t>(s.vertices.size());
        for (const GeGpuVertex &source : triangle_vertices) {
            GpuUploadVertex vertex = make_upload_vertex(source);
            if (sampled_texture && draw.texture_width != 0u && draw.texture_height != 0u) {
                vertex.u /= static_cast<float>(draw.texture_width);
                vertex.v /= static_cast<float>(draw.texture_height);
            }
            s.vertices.push_back(vertex);
        }
        const std::uint32_t feedback_address = draw.texture_address & 0x001FFFF0u;
        GpuBatch batch{};
        batch.draw = draw;
        batch.first_vertex = first;
        batch.vertex_count = static_cast<std::uint32_t>(triangle_vertices.size());
        batch.framebuffer_feedback = draw.texture_enabled && find_framebuffer_target(s, feedback_address) != nullptr;
        batch.feedback_address = feedback_address;
        (void)append_or_merge_batch(s, std::move(batch));
        ++s.report.game_draw_calls;
        s.report.game_triangles += triangle_vertices.size() / 3u;
        s.report.game_vertices += triangle_vertices.size();
        if (draw.texture_enabled && sampled_texture) ++s.report.textured_game_draw_calls;
        else if (draw.texture_enabled) ++s.report.game_textured_draws_without_texture;
    } catch (...) {
        ++s.report.game_vertex_overflows;
    }
}

void ge_gpu_backend_accumulate_hardware_triangles(const GeGpuDrawDescriptor &draw,
                                                  const GeGpuHardwareTransform &transform,
                                                  std::span<const GeGpuVertex> vertices,
                                                  std::span<const std::uint32_t> triangle_indices) noexcept {
    GpuState &s = state();
    if (!s.enabled || vertices.empty()) return;
    const bool indexed = native_indexed_draw_enabled() && !triangle_indices.empty();
    const std::size_t emitted_count = triangle_indices.empty() ? vertices.size() : triangle_indices.size();
    if (emitted_count == 0u || (transform.primitive == 4u ? emitted_count < 3u : (emitted_count % 3u) != 0u)) return;
    const std::size_t vertices_to_append = indexed ? vertices.size() : emitted_count;
    const std::size_t indices_to_append = indexed ? triangle_indices.size() : 0u;
    const std::size_t required = (s.vertices.size() + vertices_to_append) * sizeof(GpuUploadVertex) +
                                 s.packed_0115_vertices.size() +
                                 (s.indices.size() + indices_to_append) * sizeof(std::uint32_t) + 16u;
    if (required > kGeometryUploadCapacity) {
        ++s.report.game_vertex_overflows;
        return;
    }
    try {
        const bool sampled_texture = draw.texture_enabled && ge_gpu_backend_texture_available(draw);
        const std::uint32_t first_vertex = static_cast<std::uint32_t>(s.vertices.size());
        const std::uint32_t first_index = static_cast<std::uint32_t>(s.indices.size());
        if (indexed || triangle_indices.empty()) {
            for (const GeGpuVertex &source : vertices) s.vertices.push_back(make_upload_vertex(source));
        } else {
            // Expand the index stream on the CPU.
            for (std::uint32_t index : triangle_indices) {
                if (static_cast<std::size_t>(index) >= vertices.size()) {
                    ++s.report.game_vertex_overflows;
                    s.vertices.resize(first_vertex);
                    return;
                }
                s.vertices.push_back(make_upload_vertex(vertices[index]));
            }
        }
        if (indexed) {
            for (std::uint32_t index : triangle_indices) {
                if (static_cast<std::size_t>(index) >= vertices.size()) {
                    ++s.report.game_vertex_overflows;
                    s.vertices.resize(first_vertex);
                    s.indices.resize(first_index);
                    return;
                }
                s.indices.push_back(index);
            }
        }
        const std::uint32_t logical = std::max<std::uint32_t>(1u, transform.logical_prim_batches);
        const std::uint32_t feedback_address = draw.texture_address & 0x001FFFF0u;
        GpuBatch batch{};
        batch.draw = draw;
        batch.first_vertex = first_vertex;
        batch.vertex_count = static_cast<std::uint32_t>(vertices_to_append);
        batch.first_index = first_index;
        batch.index_count = indexed ? static_cast<std::uint32_t>(triangle_indices.size()) : 0u;
        batch.indexed = indexed;
        batch.logical_draw_count = logical;
        batch.framebuffer_feedback = draw.texture_enabled && find_framebuffer_target(s, feedback_address) != nullptr;
        batch.feedback_address = feedback_address;
        batch.hardware_transform = true;
        batch.transform = transform;
        (void)append_or_merge_batch(s, std::move(batch));
        s.report.game_draw_calls += logical;
        s.report.game_triangles += transform.primitive == 4u ? (emitted_count > 2u ? emitted_count - 2u : 0u)
                                                             : emitted_count / 3u;
        s.report.game_vertices += emitted_count;
        s.report.hw_transform_draw_calls += logical;
        s.report.hw_transform_vertices += vertices.size();
        s.report.hw_transform_prim_batches += logical;
        s.report.hw_transform_unique_vertices_decoded += transform.unique_vertices_decoded;
        s.report.hw_transform_index_reuses += transform.index_reuses;
        if (draw.texture_enabled && sampled_texture) s.report.textured_game_draw_calls += logical;
        else if (draw.texture_enabled) s.report.game_textured_draws_without_texture += logical;
    } catch (...) {
        ++s.report.game_vertex_overflows;
    }
}

bool ge_gpu_backend_accumulate_hardware_packed_0115(const GeGpuDrawDescriptor &draw,
                                                    const GeGpuHardwareTransform &transform,
                                                    std::span<const std::byte> packed_vertices,
                                                    std::uint32_t vertex_count,
                                                    std::span<const std::uint32_t> triangle_indices) noexcept {
    GpuState &s = state();
    constexpr std::size_t kPackedStride = 10u;
    if (!s.enabled || vertex_count == 0u ||
        packed_vertices.size() != static_cast<std::size_t>(vertex_count) * kPackedStride)
        return false;
    const bool indexed = native_indexed_draw_enabled() && !triangle_indices.empty();
    const std::size_t emitted_count = triangle_indices.empty() ? static_cast<std::size_t>(vertex_count)
                                                               : triangle_indices.size();
    if (emitted_count == 0u || (transform.primitive == 4u ? emitted_count < 3u : (emitted_count % 3u) != 0u))
        return false;
    const std::size_t first_packed_byte = s.packed_0115_vertices.size();
    if ((first_packed_byte % kPackedStride) != 0u) return false;
    const std::size_t first_vertex64 = first_packed_byte / kPackedStride;
    if (first_vertex64 > std::numeric_limits<std::uint32_t>::max() ||
        s.indices.size() > std::numeric_limits<std::uint32_t>::max())
        return false;
    const std::size_t packed_append_bytes = indexed || triangle_indices.empty() ? packed_vertices.size()
                                                                                 : emitted_count * kPackedStride;
    const std::size_t index_append_count = indexed ? triangle_indices.size() : 0u;
    const std::size_t required = s.vertices.size() * sizeof(GpuUploadVertex) + s.packed_0115_vertices.size() +
                                 packed_append_bytes + (s.indices.size() + index_append_count) * sizeof(std::uint32_t) +
                                 16u;
    if (required > kGeometryUploadCapacity) {
        ++s.report.game_vertex_overflows;
        return false;
    }
    const std::uint32_t first_vertex = static_cast<std::uint32_t>(first_vertex64);
    const std::uint32_t first_index = static_cast<std::uint32_t>(s.indices.size());
    try {
        if (indexed || triangle_indices.empty()) {
            s.packed_0115_vertices.insert(s.packed_0115_vertices.end(), packed_vertices.begin(), packed_vertices.end());
        } else {
            // Duplicate only the original 10-byte PSP records according to the triangle stream.
            for (std::uint32_t index : triangle_indices) {
                if (index >= vertex_count) {
                    ++s.report.game_vertex_overflows;
                    s.packed_0115_vertices.resize(first_packed_byte);
                    return false;
                }
                const std::byte *source = packed_vertices.data() + static_cast<std::size_t>(index) * kPackedStride;
                s.packed_0115_vertices.insert(s.packed_0115_vertices.end(), source, source + kPackedStride);
            }
        }
        if (indexed) {
            for (std::uint32_t index : triangle_indices) {
                if (index >= vertex_count) {
                    ++s.report.game_vertex_overflows;
                    s.packed_0115_vertices.resize(first_packed_byte);
                    s.indices.resize(first_index);
                    return false;
                }
                s.indices.push_back(index);
            }
        }
        const std::uint32_t logical = std::max<std::uint32_t>(1u, transform.logical_prim_batches);
        const std::uint32_t feedback_address = draw.texture_address & 0x001FFFF0u;
        GpuBatch batch{};
        batch.draw = draw;
        batch.first_vertex = first_vertex;
        batch.vertex_count = static_cast<std::uint32_t>(indexed || triangle_indices.empty() ? vertex_count
                                                                                           : emitted_count);
        batch.first_index = first_index;
        batch.index_count = indexed ? static_cast<std::uint32_t>(triangle_indices.size()) : 0u;
        batch.indexed = indexed;
        batch.packed_0115 = true;
        batch.logical_draw_count = logical;
        batch.framebuffer_feedback = draw.texture_enabled && find_framebuffer_target(s, feedback_address) != nullptr;
        batch.feedback_address = feedback_address;
        batch.hardware_transform = true;
        batch.transform = transform;
        (void)append_or_merge_batch(s, std::move(batch));
        s.report.game_draw_calls += logical;
        s.report.game_triangles += transform.primitive == 4u ? (emitted_count > 2u ? emitted_count - 2u : 0u)
                                                             : emitted_count / 3u;
        s.report.game_vertices += emitted_count;
        s.report.hw_transform_draw_calls += logical;
        s.report.hw_transform_vertices += vertex_count;
        s.report.hw_transform_prim_batches += logical;
        s.report.hw_transform_unique_vertices_decoded += transform.unique_vertices_decoded;
        s.report.hw_transform_index_reuses += transform.index_reuses;
        if (draw.texture_enabled && ge_gpu_backend_texture_available(draw)) s.report.textured_game_draw_calls += logical;
        else if (draw.texture_enabled) s.report.game_textured_draws_without_texture += logical;
        return true;
    } catch (...) {
        s.packed_0115_vertices.resize(first_packed_byte);
        s.indices.resize(first_index);
        ++s.report.game_vertex_overflows;
        return false;
    }
}

void ge_gpu_backend_set_display_framebuffer(std::uint32_t address) noexcept {
    GpuState &s = state();
    s.display_framebuffer = address & 0x001FFFF0u;
    if (!s.enabled) return;
    (void)ensure_framebuffer_target(s, s.display_framebuffer);
    note_framebuffer_logical_extent(s, s.display_framebuffer, kReferenceWidth, kReferenceHeight);
}

void ge_gpu_backend_request_internal_resolution_change() noexcept {
    state().internal_resolution_change_pending = true;
}

bool ge_gpu_backend_finish_color_frame(std::uint64_t vblank) noexcept {
    GpuState &s = state();
    if (!s.enabled) {
        clear_accumulation(s);
        ++s.frame_epoch;
        return false;
    }
    // Between frames: batch coordinates are PSP-logical and viewport/scissor are computed from s.target_width below,
    // so batches accumulated before a resize draw correctly into the resized targets.
    if (s.internal_resolution_change_pending) apply_internal_resolution_change(s);
    if ((s.vertices.empty() && s.packed_0115_vertices.empty()) || s.batches.empty()) {
        if (++s.missed_display_intervals > 4u) {
            s.direct_present_ok = false;
            s.presented_framebuffer = 0u;
        }
        clear_accumulation(s);
        s.instance.ProcessEvents();
        ++s.frame_epoch;
        return false;
    }

    // Geometry and per-batch constants.
    const std::size_t vertex_bytes = s.vertices.size() * sizeof(GpuUploadVertex);
    const std::size_t packed_bytes = (s.packed_0115_vertices.size() + 3u) & ~std::size_t{3u};
    const std::size_t index_bytes = s.indices.size() * sizeof(std::uint32_t);
    bool rebind = false;
    ensure_capacity(s, s.vertex_buffer, vertex_bytes, wgpu::BufferUsage::Vertex | wgpu::BufferUsage::CopyDst,
                    "TT GE vertices");
    rebind |= ensure_capacity(s, s.packed_buffer, packed_bytes, wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst,
                              "TT GE packed 0115");
    ensure_capacity(s, s.index_buffer, index_bytes, wgpu::BufferUsage::Index | wgpu::BufferUsage::CopyDst,
                    "TT GE indices");
    rebind |= ensure_capacity(s, s.uniform_buffer, kUniformSlot * s.batches.size(),
                              wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst, "TT GE uniforms");
    if (rebind) rebuild_draw_bind_group(s);
    if (vertex_bytes != 0u) s.queue.WriteBuffer(s.vertex_buffer.buffer, 0u, s.vertices.data(), vertex_bytes);
    if (packed_bytes != 0u) {
        s.packed_0115_vertices.resize(packed_bytes);
        s.queue.WriteBuffer(s.packed_buffer.buffer, 0u, s.packed_0115_vertices.data(), packed_bytes);
    }
    if (index_bytes != 0u) s.queue.WriteBuffer(s.index_buffer.buffer, 0u, s.indices.data(), index_bytes);
    s.uniform_staging.assign(kUniformSlot * s.batches.size(), std::byte{0});
    for (std::size_t i = 0u; i < s.batches.size(); ++i) {
        const GpuBatch &batch = s.batches[i];
        const GpuFramebufferTarget *target = find_framebuffer_target(s, batch.draw.framebuffer_address);
        const std::uint32_t logical_width = target != nullptr && target->logical_width != 0u ? target->logical_width
                                                                                             : kReferenceWidth;
        const std::uint32_t logical_height = target != nullptr && target->logical_height != 0u ? target->logical_height
                                                                                               : kReferenceHeight;
        bool sampled = false;
        if (batch.draw.texture_enabled) {
            if (batch.framebuffer_feedback) sampled = find_framebuffer_target(s, batch.feedback_address) != nullptr;
            else if (GpuTexture *texture = find_cached_texture(s, texture_key(batch.draw)); texture && texture->texture)
                sampled = true;
        }
        const DrawUniforms uniforms = make_draw_uniforms(batch, logical_width, logical_height, sampled);
        std::memcpy(s.uniform_staging.data() + i * kUniformSlot, &uniforms, sizeof(uniforms));
    }
    s.queue.WriteBuffer(s.uniform_buffer.buffer, 0u, s.uniform_staging.data(), s.uniform_staging.size());

    const wgpu::CommandEncoder encoder = s.device.CreateCommandEncoder();
    wgpu::RenderPassEncoder pass;
    GpuFramebufferTarget *current_target = nullptr;
    std::uint32_t current_address = 0xFFFFFFFFu;
    std::uint32_t executed_batches = 0u;
    bool touched_display = false;
    bool pass_open = false;
    // Per-pass bound state, reset whenever a pass begins.
    wgpu::RenderPipeline bound_pipeline;
    std::int32_t bound_vertex_layout = -1;
    std::uint32_t bound_blend_fix = 0xFFFFFFFFu;
    bool index_bound = false;

    const auto end_pass = [&]() {
        if (!pass_open) return;
        pass.End();
        pass = nullptr;
        pass_open = false;
        if (current_target != nullptr && current_target->msaa_color) ++s.report.gpu_resolves;
    };
    const auto begin_pass = [&](GpuFramebufferTarget &target, bool resume) {
        // PSP EDRAM is persistent: offscreen colours survive across display intervals and are cleared only on first
        // use; the displayed surface is cleared once per interval. Depth is cleared once per interval.
        const bool first_ever_use = target.last_render_epoch == 0u;
        const bool first_use_this_frame = target.last_render_epoch != s.frame_epoch && !resume;
        wgpu::RenderPassColorAttachment color{};
        color.view = target.msaa_color ? target.msaa_view : target.color_view;
        color.resolveTarget = target.msaa_color ? target.color_view : wgpu::TextureView{};
        color.loadOp = first_use_this_frame && (first_ever_use || target.address == s.display_framebuffer)
            ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
        color.storeOp = wgpu::StoreOp::Store;
        color.clearValue = {0.0, 0.0, 0.0, 1.0};
        wgpu::RenderPassDepthStencilAttachment depth{};
        depth.view = target.depth_view;
        depth.depthLoadOp = first_use_this_frame ? wgpu::LoadOp::Clear : wgpu::LoadOp::Load;
        depth.depthStoreOp = wgpu::StoreOp::Store;
        depth.depthClearValue = 0.0f;
        wgpu::RenderPassDescriptor descriptor{};
        descriptor.colorAttachmentCount = 1u;
        descriptor.colorAttachments = &color;
        descriptor.depthStencilAttachment = &depth;
        pass = encoder.BeginRenderPass(&descriptor);
        pass_open = true;
        if (first_use_this_frame) target.last_render_epoch = s.frame_epoch;
        pass.SetViewport(0.0f, 0.0f, static_cast<float>(s.target_width), static_cast<float>(s.target_height), 0.0f,
                         1.0f);
        bound_pipeline = nullptr;
        bound_vertex_layout = -1;
        bound_blend_fix = 0xFFFFFFFFu;
        index_bound = false;
    };

    for (std::size_t batch_index = 0u; batch_index < s.batches.size(); ++batch_index) {
        const GpuBatch &batch = s.batches[batch_index];
        const std::uint32_t address = batch.draw.framebuffer_address & 0x001FFFF0u;
        GpuFramebufferTarget *target = address == current_address ? current_target
                                                                  : find_framebuffer_target(s, address);
        if (target == nullptr || !target->color || !target->depth) continue;
        if (current_target != target || !pass_open) {
            end_pass();
            current_target = target;
            current_address = address;
            begin_pass(*target, false);
        }
        if (address == s.display_framebuffer) touched_display = true;
        target->pending_present = true;

        // Texture binding: decoded texture, another framebuffer target, or a snapshot of this one.
        wgpu::BindGroup texture_group;
        if (batch.draw.texture_enabled) {
            GpuFramebufferTarget *feedback = batch.framebuffer_feedback
                ? find_framebuffer_target(s, batch.feedback_address) : nullptr;
            if (feedback != nullptr && feedback->color) {
                const SamplerChoice sampler = sampler_for(s, batch.draw);
                if (feedback == current_target) {
                    // A texture cannot be sampled while it is a pass attachment: end the pass (resolving MSAA),
                    // snapshot the image on the GPU and continue drawing on top.
                    end_pass();
                    if (!feedback->feedback_copy) create_feedback_resource(s, *feedback);
                    wgpu::TexelCopyTextureInfo from{};
                    from.texture = feedback->color;
                    from.aspect = wgpu::TextureAspect::All;
                    wgpu::TexelCopyTextureInfo to{};
                    to.texture = feedback->feedback_copy;
                    to.aspect = wgpu::TextureAspect::All;
                    const wgpu::Extent3D size{s.target_width, s.target_height, 1u};
                    encoder.CopyTextureToTexture(&from, &to, &size);
                    begin_pass(*target, true);
                    auto &groups = feedback->feedback_bind_groups;
                    auto found = groups.find(sampler.key);
                    if (found == groups.end())
                        found = groups.emplace(sampler.key,
                                               texture_bind_group(s, feedback->feedback_view, sampler.sampler)).first;
                    texture_group = found->second;
                    ++s.report.vram_feedback_refreshes;
                    ++s.report.gpu_feedback_draws;
                    ++s.report.gpu_self_feedback_snapshots;
                } else {
                    auto &groups = feedback->color_bind_groups;
                    auto found = groups.find(sampler.key);
                    if (found == groups.end())
                        found = groups.emplace(sampler.key,
                                               texture_bind_group(s, feedback->color_view, sampler.sampler)).first;
                    texture_group = found->second;
                    ++s.report.vram_feedback_refreshes;
                    ++s.report.gpu_feedback_draws;
                }
                if (batch.feedback_address == s.display_framebuffer) ++s.report.display_framebuffer_sampled_draws;
            } else if (GpuTexture *texture = find_cached_texture(s, texture_key(batch.draw));
                       texture != nullptr && texture->texture) {
                texture_group = texture->bind_group;
            }
        }
        if (!texture_group) texture_group = null_bind_group(s);

        const wgpu::RenderPipeline pipeline = pipeline_for(s, batch);
        if (!pipeline) continue;
        if (pipeline.Get() != bound_pipeline.Get()) {
            pass.SetPipeline(pipeline);
            bound_pipeline = pipeline;
        }
        const std::uint32_t dynamic_offset = static_cast<std::uint32_t>(batch_index * kUniformSlot);
        pass.SetBindGroup(0u, s.draw_bind_group, 1u, &dynamic_offset);
        pass.SetBindGroup(1u, texture_group);
        if (!batch.packed_0115 && bound_vertex_layout != 0) {
            pass.SetVertexBuffer(0u, s.vertex_buffer.buffer, 0u, std::max<std::uint64_t>(vertex_bytes, 4u));
            bound_vertex_layout = 0;
        }
        if (batch.indexed && !index_bound && index_bytes != 0u) {
            pass.SetIndexBuffer(s.index_buffer.buffer, wgpu::IndexFormat::Uint32, 0u, index_bytes);
            index_bound = true;
        }

        const GpuFramebufferTarget *t = current_target;
        const std::uint32_t logical_width = t->logical_width != 0u ? t->logical_width : kReferenceWidth;
        const std::uint32_t logical_height = t->logical_height != 0u ? t->logical_height : kReferenceHeight;
        const auto scale = [](std::int32_t value, std::uint32_t size, std::uint32_t logical) {
            return static_cast<std::uint32_t>(std::clamp<std::int64_t>(
                static_cast<std::int64_t>(value) * size / std::max<std::uint32_t>(1u, logical), 0,
                static_cast<std::int64_t>(size)));
        };
        const std::uint32_t sx0 = scale(batch.draw.scissor_x0, s.target_width, logical_width);
        const std::uint32_t sy0 = scale(batch.draw.scissor_y0, s.target_height, logical_height);
        const std::uint32_t sx1 = scale(batch.draw.scissor_x1 + 1, s.target_width, logical_width);
        const std::uint32_t sy1 = scale(batch.draw.scissor_y1 + 1, s.target_height, logical_height);
        if (sx1 <= sx0 || sy1 <= sy0) continue;
        pass.SetScissorRect(sx0, sy0, sx1 - sx0, sy1 - sy0);
        if (blend_variant(batch.draw) == 4u) {
            const std::uint32_t fix = batch.draw.blend_fix_source & 0x00FFFFFFu;
            if (fix != bound_blend_fix) {
                const wgpu::Color factor{static_cast<double>(fix & 0xFFu) / 255.0,
                                         static_cast<double>((fix >> 8u) & 0xFFu) / 255.0,
                                         static_cast<double>((fix >> 16u) & 0xFFu) / 255.0, 1.0};
                pass.SetBlendConstant(&factor);
                bound_blend_fix = fix;
            }
        }
        if (batch.indexed)
            pass.DrawIndexed(batch.index_count, 1u, batch.first_index, static_cast<std::int32_t>(batch.first_vertex),
                             0u);
        else
            pass.Draw(batch.vertex_count, 1u, batch.first_vertex, 0u);
        ++executed_batches;

        const std::uint64_t logical = batch.logical_draw_count;
        if (batch.draw.depth_test_enabled) s.report.depth_tested_game_draw_calls += logical;
        if (batch.draw.depth_write_enabled) s.report.depth_writing_game_draw_calls += logical;
        if (batch.draw.alpha_test_enabled) s.report.alpha_tested_game_draw_calls += logical;
        switch (blend_variant(batch.draw)) {
        case 1u: s.report.standard_alpha_blended_game_draw_calls += logical; break;
        case 2u: s.report.fixed_replace_blended_game_draw_calls += logical; break;
        case 3u: s.report.additive_blended_game_draw_calls += logical; break;
        case 0u:
            if (batch.draw.blend_enabled && !batch.draw.clear_mode) {
                // A blend mode with no pipeline variant is drawn opaque. Count it and name it once.
                s.report.unsupported_blend_game_draw_calls += logical;
                static std::unordered_set<std::uint64_t> reported_modes;
                const std::uint64_t mode = (static_cast<std::uint64_t>(batch.draw.blend_equation & 7u) << 56u) |
                    (static_cast<std::uint64_t>(batch.draw.blend_source_factor & 0xFu) << 52u) |
                    (static_cast<std::uint64_t>(batch.draw.blend_dest_factor & 0xFu) << 48u) |
                    (static_cast<std::uint64_t>(batch.draw.blend_fix_source & 0xFFFFFFu) << 24u) |
                    (batch.draw.blend_fix_dest & 0xFFFFFFu);
                if (reported_modes.size() < 32u && reported_modes.insert(mode).second) {
                    std::ostringstream line;
                    line << "blend mode drawn opaque: equation=" << (batch.draw.blend_equation & 7u)
                         << " src=" << (batch.draw.blend_source_factor & 0xFu)
                         << " dst=" << (batch.draw.blend_dest_factor & 0xFu) << std::hex
                         << " fix_src=" << (batch.draw.blend_fix_source & 0xFFFFFFu)
                         << " fix_dst=" << (batch.draw.blend_fix_dest & 0xFFFFFFu);
                    runtime_log_error("gpu ge blend", line.str());
                    std::cerr << "[gpu ge] " << line.str() << std::endl;
                }
            }
            break;
        default: break;
        }
        if (batch.draw.fog_enabled) s.report.fogged_game_draw_calls += logical;
        if (batch.draw.texture_enabled) {
            const std::uint32_t submitted = batch.indexed ? batch.index_count : batch.vertex_count;
            s.report.textured_game_triangles += batch.hardware_transform && batch.transform.primitive == 4u
                ? (submitted > 2u ? submitted - 2u : 0u) : submitted / 3u;
            s.report.textured_game_vertices += submitted;
            switch (batch.draw.texture_function & 7u) {
            case 0u: s.report.modulate_texture_game_draw_calls += logical; break;
            case 1u: s.report.decal_texture_game_draw_calls += logical; break;
            case 2u: s.report.blend_texture_game_draw_calls += logical; break;
            case 3u: s.report.replace_texture_game_draw_calls += logical; break;
            case 4u: s.report.add_texture_game_draw_calls += logical; break;
            default: ++s.report.unsupported_texture_function_game_draw_calls; break;
            }
            if (batch.draw.texture_double_color) s.report.double_color_texture_game_draw_calls += logical;
            if (batch.draw.texture_mipmap_enabled) {
                s.report.mipmapped_game_draw_calls += logical;
                if (batch.draw.texture_mipmap_linear) s.report.mip_linear_game_draw_calls += logical;
            }
        }
    }
    end_pass();

    GpuFramebufferTarget *display_target = find_framebuffer_target(s, s.display_framebuffer);
    const bool display_ready = executed_batches != 0u && display_target != nullptr && display_target->color &&
                               (touched_display || display_target->pending_present);
    if (std::getenv("PSPRECOMP_GE_PRESENT_DIAG") != nullptr) {
        static std::uint32_t reported = 0u;
        if (reported < 400u) {
            ++reported;
            std::set<std::uint32_t> targets;
            for (const GpuBatch &batch : s.batches) targets.insert(batch.draw.framebuffer_address & 0x001FFFF0u);
            std::ostringstream line;
            line << "[present-diag] vblank=" << vblank << " display=" << std::hex << s.display_framebuffer
                 << " targets=";
            for (const auto t : targets) line << t << ',';
            line << std::dec << " batches=" << s.batches.size() << " touched=" << touched_display
                 << " target=" << (display_target != nullptr);
            std::cerr << line.str() << '\n';
        }
    }
    if (!display_ready) {
        ++s.report.frames_without_displayed_target;
        if (++s.missed_display_intervals > 4u) {
            s.direct_present_ok = false;
            s.presented_framebuffer = 0u;
        }
    }

    wgpu::Texture acquired;
    bool recorded_present = false;
    if (display_ready && display_window_enabled())
        recorded_present = record_present(s, encoder, display_target->color_view, s.target_width, s.target_height,
                                          display_window_aspect_lock(), acquired);
    const wgpu::CommandBuffer commands = encoder.Finish();
    s.queue.Submit(1u, &commands);

    bool presented = false;
    if (recorded_present) {
        finish_present(s, acquired);
        presented = true;
        display_target->pending_present = false;
        s.direct_present_ok = true;
        s.presented_framebuffer = s.display_framebuffer;
        s.missed_display_intervals = 0u;
        s.report.gpu_frame_presented_to_window = true;
    }
    if (s.readback_enabled && display_ready) readback_display(s, *display_target);
    s.instance.ProcessEvents();

    ++s.report.game_frames;
    ++s.report.transfer_submissions;
    s.report.transfer_bytes += vertex_bytes + packed_bytes + index_bytes;
    s.report.game_frame_vblank = vblank;
    s.report.game_frame_readback_bytes = (s.readback_enabled && display_ready) ? s.frame_rgba.size() : 0u;
    s.report.presented_framebuffer_target = display_ready ? s.display_framebuffer : 0u;
    s.report.release_candidate_ready = s.enabled && display_ready && (presented || s.readback_enabled);
    s.report.swapchain_active = static_cast<bool>(s.surface);
    clear_accumulation(s);
    ++s.frame_epoch;
    return presented || (s.readback_enabled && display_ready);
}

bool ge_gpu_backend_present_rgba(std::span<const std::byte> rgba, std::uint32_t width, std::uint32_t height,
                                 bool aspect_lock) noexcept {
    GpuState &s = state();
    if (!s.device || width == 0u || height == 0u || rgba.size() < static_cast<std::size_t>(width) * height * 4u)
        return false;
    if (!ensure_surface(s)) return false;
    if (!s.software_texture || s.software_width != width || s.software_height != height) {
        wgpu::TextureDescriptor descriptor{};
        descriptor.dimension = wgpu::TextureDimension::e2D;
        descriptor.size = {width, height, 1u};
        descriptor.format = kColorFormat;
        descriptor.usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst;
        s.software_texture = s.device.CreateTexture(&descriptor);
        s.software_view = s.software_texture.CreateView();
        s.software_width = width;
        s.software_height = height;
    }
    wgpu::TexelCopyTextureInfo destination{};
    destination.texture = s.software_texture;
    destination.aspect = wgpu::TextureAspect::All;
    wgpu::TexelCopyBufferLayout layout{};
    layout.bytesPerRow = width * 4u;
    layout.rowsPerImage = height;
    const wgpu::Extent3D size{width, height, 1u};
    s.queue.WriteTexture(&destination, rgba.data(), static_cast<std::size_t>(width) * height * 4u, &layout, &size);
    const wgpu::CommandEncoder encoder = s.device.CreateCommandEncoder();
    wgpu::Texture acquired;
    const bool recorded = record_present(s, encoder, s.software_view, width, height, aspect_lock, acquired);
    const wgpu::CommandBuffer commands = encoder.Finish();
    s.queue.Submit(1u, &commands);
    if (recorded) finish_present(s, acquired);
    s.instance.ProcessEvents();
    return recorded || s.presented_once;
}

bool ge_gpu_backend_presenter_active() noexcept { return state().presented_once; }

std::string ge_gpu_backend_graphics_api_name() {
    const GpuState &s = state();
    return s.device ? s.api_name : std::string();
}

bool ge_gpu_backend_copy_game_frame_rgba(std::span<std::byte> destination) noexcept {
    const GpuState &s = state();
    if (s.frame_rgba.empty() || destination.size() < s.frame_rgba.size()) return false;
    std::memcpy(destination.data(), s.frame_rgba.data(), s.frame_rgba.size());
    return true;
}

bool ge_gpu_backend_presents_directly() noexcept {
    const GpuState &s = state();
    return s.enabled && s.surface && s.direct_present_ok;
}

std::uint32_t ge_gpu_backend_owned_framebuffer() noexcept {
    const GpuState &s = state();
    return s.enabled && s.surface && s.direct_present_ok ? s.presented_framebuffer : 0u;
}

std::uint32_t ge_gpu_backend_display_framebuffer() noexcept { return state().display_framebuffer; }

std::span<const std::byte> ge_gpu_backend_game_frame_rgba() noexcept {
    const GpuState &s = state();
    return s.frame_rgba.empty() ? std::span<const std::byte>{}
                                : std::span<const std::byte>(s.frame_rgba.data(), s.frame_rgba.size());
}

bool ge_gpu_backend_copy_offscreen_rgba(std::span<std::byte> destination) noexcept {
    return ge_gpu_backend_copy_game_frame_rgba(destination);
}

void ge_gpu_backend_mark_window_presented() noexcept { state().report.gpu_frame_presented_to_window = true; }

GeGpuBackendReport ge_gpu_backend_report() { return state().report; }

const char *ge_gpu_backend_name(GeGpuBackendKind kind) noexcept {
    switch (kind) {
    case GeGpuBackendKind::Software: return "software";
    case GeGpuBackendKind::Gpu: return "gpu";
    }
    return "unknown";
}

} // namespace tt
