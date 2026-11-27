/*
----------------------------------------------------------------
Contents:
This file implements cross API graphics hardware interface: devices, memory, bindless shader resources,
command lists, timelines and windows with presentation.

----------------------------------------------------------------
Code info:
- fnd_gfx prefix
- FUNDATIO_GRAPHICS_IMPL macro to build
- User must pick target graphics API by using of the macros below:
    - FUNDATIO_GRAPHICS_VULKAN
- Optional FUNDATIO_GRAPHICS_VALIDATE macro enables API validation layers

----------------------------------------------------------------
Usage:
- Create library with fnd_gfx_create_library, pick hardware with fnd_gfx_library_query_hardware_*
- Create hardware with fnd_gfx_create_hardware, request work groups per command domain and shader resource limits
- Create resources (staging, buffers, textures, samplers), bind them via fnd_gfx_*_bind to get shader indices
- Record command lists with fnd_gfx_create_commands, declare resource uses with fnd_gfx_cmd_use_*
- Submit with fnd_gfx_commands_submit, order work with timelines
- For windows: fnd_gfx_window_acquire, render image, fnd_gfx_window_present

----------------------------------------------------------------
Requirements:
- Vulkan 1.3 hardware with bindless descriptor indexing
- Support is checked at hardware creation, unsupported hardware yields NULL

----------------------------------------------------------------
Threading:
- Different objects may be used from different threads at the same time
- An object must not be freed while another thread uses it
- Library and window functions must be called from the main thread
- Command lists of the same (domain, aindex) must be created, recorded and freed by one thread at a time
- Submitting, binding and creating resources is thread safe

----------------------------------------------------------------
Lifetime:
- An object may be freed only after all GPU work using it has completed
- A command list must not be pending on the GPU when it is reused as parent or freed
- Shader indices of a resource are released when the resource is freed

----------------------------------------------------------------
Synchronization:
- fnd_gfx_cmd_use_* orders a resource use against earlier and later work submitted to the same (domain, work group)
- Everything else is ordered by timelines only
- Timeline waits order all memory accesses, resources need no ownership transfers
- Staging needs no use declarations
- Host writes to staging are visible to work submitted afterwards
- GPU writes to staging are visible to the host once a later timeline signal is reached

----------------------------------------------------------------
Failure:
- Create functions return NULL, int functions return 0
- Bind functions return FND_GFX_INVALID_INDEX
- Contract violations while recording commands are asserted

----------------------------------------------------------------
Dependencies:
- each graphics API have own compilation requirements:
    - FUNDATIO_GRAPHICS_VULKAN
        - Vulkan 1.3 headers, no -lvulkan needed (volk loads the driver at runtime)
        - volk, included from "../../../depedency/volk"
        - GLFW 3.3 or newer (-lglfw), 3.4 also shares the volk loader with GLFW
        - fundatio/algorithm/partitioner.h, fundatio/platform/threads.h
        - Linux: -ldl
        - FUNDATIO_GRAPHICS_VALIDATE: VK_LAYER_KHRONOS_validation installed (Vulkan SDK)
*/

#ifndef FUNDATIO_GRAPHICS_H
#define FUNDATIO_GRAPHICS_H

// ===========================
// Dependency

#include <stdint.h>

// ===========================
// Limits

#define FND_GFX_INVALID_INDEX           UINT32_MAX
#define FND_GFX_MAX_SUBMIT_ITEMS        16      // max lists, waits and signals per submit / present
#define FND_GFX_MAX_COLOR_ATTACHMENTS   8       // also limited by hardware (at least 4)
#define FND_GFX_MAX_CONSTANTS_BYTES     128     // constants range shared by all shader stages

// ===========================
// Enumerations

typedef enum fnd_gfx_command_domain {
    fnd_gfx_command_domain_transfer,    // transfer commands
    fnd_gfx_command_domain_compute,     // transfer and compute commands
    fnd_gfx_command_domain_graphics,    // transfer, compute and graphics commands
    fnd_gfx_command_domain_count
} fnd_gfx_command_domain;

typedef enum fnd_gfx_resource_type {
    fnd_gfx_resource_type_uniform_buffer,
    fnd_gfx_resource_type_storage_buffer,
    fnd_gfx_resource_type_sampled_texture,
    fnd_gfx_resource_type_storage_texture,
    fnd_gfx_resource_type_sampler,
    fnd_gfx_resource_type_count
} fnd_gfx_resource_type;

// How a resource is accessed, see fnd_gfx_cmd_use_*
typedef enum fnd_gfx_use {
    fnd_gfx_use_none,                       // nothing earlier to order against (first use, or ordered by a timeline), contents are discarded
    fnd_gfx_use_copy_source,
    fnd_gfx_use_copy_target,
    fnd_gfx_use_shader_read,                // uniform / storage buffer reads, sampled textures
    fnd_gfx_use_shader_read_write,          // storage buffers and storage textures
    fnd_gfx_use_color_attachment,
    fnd_gfx_use_depth_stencil_attachment,
    fnd_gfx_use_present                     // window images only
} fnd_gfx_use;

// ===========================
// Utility Structs

typedef struct fnd_gfx_color {
    float r, g, b, a;
} fnd_gfx_color;

// ===========================
// Library
// Only one library may exist at a time

typedef struct fnd_gfx_library_create_info {
    int enable_windowing;   // required by hardware with windowing
} fnd_gfx_library_create_info;

typedef struct fnd_gfx_library fnd_gfx_library;
fnd_gfx_library* fnd_gfx_create_library(const fnd_gfx_library_create_info* info);
void fnd_gfx_free_library(fnd_gfx_library*);

// detected devices count
uint32_t    fnd_gfx_library_query_hardware_count(fnd_gfx_library*);

// name owned by library, NULL for invalid index
const char* fnd_gfx_library_query_hardware_name(fnd_gfx_library*, uint32_t index);

// whether hardware meets the requirements of this library
int         fnd_gfx_library_query_hardware_supported(fnd_gfx_library*, uint32_t index);

// whether hardware can present to windows
int         fnd_gfx_library_query_hardware_windowing_support(fnd_gfx_library*, uint32_t index);

// how many work groups of domain truly work simultaneously
uint8_t     fnd_gfx_library_query_hardware_concurrent_work_groups(fnd_gfx_library*, uint32_t index, fnd_gfx_command_domain domain);

// ===========================
// Hardware

typedef struct fnd_gfx_hardware_create_info {
    uint32_t    hardware_index;                                         // library detected hardware index
    int         enable_windowing;                                       // enable windowing on this hardware
    uint8_t     work_groups_per_domain[fnd_gfx_command_domain_count];   // 0 disables the domain
    uint32_t    shader_resources_limit[fnd_gfx_resource_type_count];    // maximum objects of type accessed by shaders
} fnd_gfx_hardware_create_info;

typedef struct fnd_gfx_hardware fnd_gfx_hardware;
fnd_gfx_hardware* fnd_gfx_create_hardware(fnd_gfx_library*, const fnd_gfx_hardware_create_info* info);
void fnd_gfx_free_hardware(fnd_gfx_hardware*);

// Wait till hardware has no work at all
int fnd_gfx_hardware_wait_idle(fnd_gfx_hardware*);

// ===========================
// Timeline

typedef struct fnd_gfx_timeline_create_info {
    uint64_t initial_value;
} fnd_gfx_timeline_create_info;

typedef struct fnd_gfx_timeline fnd_gfx_timeline;
fnd_gfx_timeline* fnd_gfx_create_timeline(fnd_gfx_hardware*, const fnd_gfx_timeline_create_info* info);
void fnd_gfx_free_timeline(fnd_gfx_timeline*);

int fnd_gfx_timeline_signal     (fnd_gfx_timeline*, uint64_t value);    // set value from CPU
int fnd_gfx_timeline_wait       (fnd_gfx_timeline*, uint64_t value);    // CPU wait until value is reached
int fnd_gfx_timeline_query_value(fnd_gfx_timeline*, uint64_t* value);   // highest reached value

// ===========================
// Command List

typedef struct fnd_gfx_commands fnd_gfx_commands;
typedef void (*fnd_gfx_commands_recorder_func)(fnd_gfx_commands* commands, void* params);

typedef struct fnd_gfx_commands_create_info {
    fnd_gfx_command_domain          domain; // allowed command types, domain must have work groups
    uint8_t                         aindex; // selects allocator, see threading contract
    fnd_gfx_commands*               parent; // previous list of same (domain, aindex) to reuse, always consumed
    fnd_gfx_commands_recorder_func  record; // recorder callback
    void*                           params; // recorder callback parameters
} fnd_gfx_commands_create_info;

fnd_gfx_commands* fnd_gfx_create_commands(fnd_gfx_hardware*, const fnd_gfx_commands_create_info* info);
void fnd_gfx_free_commands(fnd_gfx_commands*);

typedef struct fnd_gfx_submit_info {
    uint8_t                     work_group;     // target work group of lists domain

    uint32_t                    wait_count;
    fnd_gfx_timeline* const*    wait_timelines;
    const uint64_t*             wait_values;

    uint32_t                    signal_count;
    fnd_gfx_timeline* const*    signal_timelines;
    const uint64_t*             signal_values;
} fnd_gfx_submit_info;

// lists must share hardware and domain
int fnd_gfx_commands_submit(uint32_t count, fnd_gfx_commands* const* lists, const fnd_gfx_submit_info* info);

// ==========================
// Staging
// Host visible memory, only used by copy commands

typedef struct fnd_gfx_staging_create_info {
    uint64_t bytes;
} fnd_gfx_staging_create_info;

typedef struct fnd_gfx_staging fnd_gfx_staging;
fnd_gfx_staging* fnd_gfx_create_staging(fnd_gfx_hardware*, const fnd_gfx_staging_create_info* info);
void fnd_gfx_free_staging(fnd_gfx_staging*);

// host coherent memory, valid until staging is freed
void* fnd_gfx_staging_query_pointer(fnd_gfx_staging*);

// ===========================
// Buffer

typedef enum fnd_gfx_buffer_usage_bits {
    fnd_gfx_buffer_usage_uniform        = 1 << 0,
    fnd_gfx_buffer_usage_storage        = 1 << 1,
    fnd_gfx_buffer_usage_copy_source    = 1 << 2,
    fnd_gfx_buffer_usage_copy_target    = 1 << 3,
} fnd_gfx_buffer_usage_bits;
typedef uint32_t fnd_gfx_buffer_usage;

typedef struct fnd_gfx_buffer_create_info {
    uint64_t                bytes;
    fnd_gfx_buffer_usage    usage;
} fnd_gfx_buffer_create_info;

typedef struct fnd_gfx_buffer fnd_gfx_buffer;
fnd_gfx_buffer* fnd_gfx_create_buffer(fnd_gfx_hardware*, const fnd_gfx_buffer_create_info* info);
void fnd_gfx_free_buffer(fnd_gfx_buffer*);

uint64_t fnd_gfx_buffer_query_bytes(fnd_gfx_buffer*);

// shader index, type is uniform_buffer or storage_buffer and must match usage
uint32_t fnd_gfx_buffer_bind(fnd_gfx_buffer*, fnd_gfx_resource_type type);

// ==========================
// Texture

typedef enum fnd_gfx_texture_usage_bits {
    fnd_gfx_texture_usage_sampled                   = 1 << 0,
    fnd_gfx_texture_usage_storage                   = 1 << 1,
    fnd_gfx_texture_usage_color_attachment          = 1 << 2,
    fnd_gfx_texture_usage_depth_stencil_attachment  = 1 << 3,
    fnd_gfx_texture_usage_copy_source               = 1 << 4,
    fnd_gfx_texture_usage_copy_target               = 1 << 5,
} fnd_gfx_texture_usage_bits;
typedef uint32_t fnd_gfx_texture_usage;

typedef enum fnd_gfx_texture_type {
    fnd_gfx_texture_type_1d,
    fnd_gfx_texture_type_2d,
    fnd_gfx_texture_type_3d,
    fnd_gfx_texture_type_cubemap,   // array_length multiple of 6
} fnd_gfx_texture_type;

typedef enum fnd_gfx_texture_format {
    fnd_gfx_texture_format_undefined = 0,

    // 8-bit
    fnd_gfx_texture_format_r8_unorm,
    fnd_gfx_texture_format_rg8_unorm,
    fnd_gfx_texture_format_rgba8_unorm,
    fnd_gfx_texture_format_rgba8_srgb,
    fnd_gfx_texture_format_bgra8_unorm,
    fnd_gfx_texture_format_bgra8_srgb,

    // 16-bit float
    fnd_gfx_texture_format_r16_float,
    fnd_gfx_texture_format_rg16_float,
    fnd_gfx_texture_format_rgba16_float,

    // 32-bit float
    fnd_gfx_texture_format_r32_float,
    fnd_gfx_texture_format_rg32_float,
    fnd_gfx_texture_format_rgba32_float,

    // Depth / stencil
    fnd_gfx_texture_format_depth16_unorm,
    fnd_gfx_texture_format_depth24_unorm_stencil8,
    fnd_gfx_texture_format_depth32_float,
} fnd_gfx_texture_format;

typedef struct fnd_gfx_texture_dimensions {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
} fnd_gfx_texture_dimensions;

typedef struct fnd_gfx_texture_create_info {
    fnd_gfx_texture_type        type;
    fnd_gfx_texture_usage       usage;
    fnd_gfx_texture_format      format;
    fnd_gfx_texture_dimensions  dimensions;     // unused dimensions are 1
    uint32_t                    array_length;   // at least 1
    uint32_t                    mip_levels;     // at least 1
} fnd_gfx_texture_create_info;

typedef struct fnd_gfx_texture fnd_gfx_texture;
fnd_gfx_texture* fnd_gfx_create_texture(fnd_gfx_hardware*, const fnd_gfx_texture_create_info* info);
void fnd_gfx_free_texture(fnd_gfx_texture*);

fnd_gfx_texture_dimensions fnd_gfx_texture_query_dimensions(fnd_gfx_texture*);
fnd_gfx_texture_format     fnd_gfx_texture_query_format(fnd_gfx_texture*);

// shader index, type is sampled_texture or storage_texture and must match usage
uint32_t fnd_gfx_texture_bind(fnd_gfx_texture*, fnd_gfx_resource_type type);

// ==========================
// Sampler

typedef enum fnd_gfx_sampler_filter {
    fnd_gfx_sampler_filter_nearest,
    fnd_gfx_sampler_filter_linear,
} fnd_gfx_sampler_filter;

typedef enum fnd_gfx_sampler_wrapping {
    fnd_gfx_sampler_wrapping_repeat,
    fnd_gfx_sampler_wrapping_repeat_mirrored,
    fnd_gfx_sampler_wrapping_repeat_clamp_coordinates,
    fnd_gfx_sampler_wrapping_repeat_clamp_texture       // opaque black outside
} fnd_gfx_sampler_wrapping;

typedef struct fnd_gfx_sampler_create_info {
    fnd_gfx_sampler_filter      mag_filter;
    fnd_gfx_sampler_filter      min_filter;
    fnd_gfx_sampler_filter      mipmap_filter;

    fnd_gfx_sampler_wrapping    x_coord_wrapping;
    fnd_gfx_sampler_wrapping    y_coord_wrapping;
    fnd_gfx_sampler_wrapping    z_coord_wrapping;
    int                         unnormalized_coordinates;

    float                       min_lod, max_lod;
    float                       mip_lod_bias;
} fnd_gfx_sampler_create_info;

typedef struct fnd_gfx_sampler fnd_gfx_sampler;
fnd_gfx_sampler* fnd_gfx_create_sampler(fnd_gfx_hardware*, const fnd_gfx_sampler_create_info* info);
void fnd_gfx_free_sampler(fnd_gfx_sampler*);

uint32_t fnd_gfx_sampler_bind(fnd_gfx_sampler*);

// ===========================
// Shader

typedef enum fnd_gfx_shader_stage {
    fnd_gfx_shader_stage_vertex,
    fnd_gfx_shader_stage_pixel,
    fnd_gfx_shader_stage_count
} fnd_gfx_shader_stage;

typedef struct fnd_gfx_shader_create_info {
    const uint32_t* code;   // SPIR-V, entry point "main"
    uint32_t        bytes;
} fnd_gfx_shader_create_info;

typedef struct fnd_gfx_shader fnd_gfx_shader;
fnd_gfx_shader* fnd_gfx_create_shader(fnd_gfx_hardware*, const fnd_gfx_shader_create_info* info);
void fnd_gfx_free_shader(fnd_gfx_shader*);

// ===========================
// Graphics Pipeline
// Vertices are pulled by shaders, viewport and scissors are set by commands

typedef enum fnd_gfx_load_op {
    fnd_gfx_load_op_load,       // keep previous contents
    fnd_gfx_load_op_clear,      // clear at start
    fnd_gfx_load_op_dont_care   // undefined (fast)
} fnd_gfx_load_op;

typedef enum fnd_gfx_store_op {
    fnd_gfx_store_op_store,     // keep result
    fnd_gfx_store_op_dont_care  // discard after rendering
} fnd_gfx_store_op;

typedef struct fnd_gfx_pipeline_attachment_state {
    uint32_t                        color_attachments_count;
    const fnd_gfx_texture_format*   color_attachments_formats;
    fnd_gfx_texture_format          depth_stencil_format;       // undefined for none
} fnd_gfx_pipeline_attachment_state;

typedef enum fnd_gfx_primitive_topology {
    fnd_gfx_primitive_topology_point_list,
    fnd_gfx_primitive_topology_line_list,
    fnd_gfx_primitive_topology_line_strip,
    fnd_gfx_primitive_topology_triangle_list,
    fnd_gfx_primitive_topology_triangle_strip
} fnd_gfx_primitive_topology;

typedef struct fnd_gfx_pipeline_input_assembler_state {
    fnd_gfx_primitive_topology topology;
} fnd_gfx_pipeline_input_assembler_state;

typedef enum fnd_gfx_cull_mode {
    fnd_gfx_cull_mode_none,
    fnd_gfx_cull_mode_front,
    fnd_gfx_cull_mode_back,
    fnd_gfx_cull_mode_front_and_back
} fnd_gfx_cull_mode;

typedef enum fnd_gfx_fill_mode {
    fnd_gfx_fill_mode_solid,
    fnd_gfx_fill_mode_wireframe     // optional hardware feature
} fnd_gfx_fill_mode;

typedef struct fnd_gfx_pipeline_rasterizer_state {
    fnd_gfx_cull_mode   cull_mode;      // front face is counter clockwise
    fnd_gfx_fill_mode   fill_mode;
    int                 depth_clamp_enable;     // optional hardware feature
} fnd_gfx_pipeline_rasterizer_state;

typedef enum fnd_gfx_blend_op {
    fnd_gfx_blend_op_add = 0,
    fnd_gfx_blend_op_subtract,
    fnd_gfx_blend_op_reverse_subtract,
    fnd_gfx_blend_op_min,
    fnd_gfx_blend_op_max
} fnd_gfx_blend_op;

typedef enum fnd_gfx_blend_factor {
    fnd_gfx_blend_factor_zero = 0,
    fnd_gfx_blend_factor_one,

    fnd_gfx_blend_factor_src_color,
    fnd_gfx_blend_factor_one_minus_src_color,

    fnd_gfx_blend_factor_dst_color,
    fnd_gfx_blend_factor_one_minus_dst_color,

    fnd_gfx_blend_factor_src_alpha,
    fnd_gfx_blend_factor_one_minus_src_alpha,

    fnd_gfx_blend_factor_dst_alpha,
    fnd_gfx_blend_factor_one_minus_dst_alpha,

    fnd_gfx_blend_factor_src_alpha_saturate
} fnd_gfx_blend_factor;

// applied to all color attachments
typedef struct fnd_gfx_pipeline_blend_state {
    int                     blend_enable;
    fnd_gfx_blend_op        blend_op;
    fnd_gfx_blend_factor    src_factor;
    fnd_gfx_blend_factor    dst_factor;
    fnd_gfx_blend_op        alpha_blend_op;
    fnd_gfx_blend_factor    alpha_src_factor;
    fnd_gfx_blend_factor    alpha_dst_factor;
} fnd_gfx_pipeline_blend_state;

typedef enum fnd_gfx_compare_op {
    fnd_gfx_compare_op_less = 0,
    fnd_gfx_compare_op_less_or_equal,
    fnd_gfx_compare_op_greater,
    fnd_gfx_compare_op_greater_or_equal,
    fnd_gfx_compare_op_equal,
    fnd_gfx_compare_op_not_equal,
    fnd_gfx_compare_op_never,
    fnd_gfx_compare_op_always
} fnd_gfx_compare_op;

typedef struct fnd_gfx_pipeline_depth_stencil_state {
    int                 depth_test_enable;
    int                 depth_write_enable;
    fnd_gfx_compare_op  depth_compare_op;
} fnd_gfx_pipeline_depth_stencil_state;

typedef struct fnd_gfx_pipeline_create_info {
    fnd_gfx_shader*                         shaders[fnd_gfx_shader_stage_count];   // vertex required
    fnd_gfx_pipeline_attachment_state       attachment_state;
    fnd_gfx_pipeline_input_assembler_state  input_assembler_state;
    fnd_gfx_pipeline_rasterizer_state       rasterizer_state;
    fnd_gfx_pipeline_blend_state            blend_state;
    fnd_gfx_pipeline_depth_stencil_state    depth_stencil_state;
} fnd_gfx_pipeline_create_info;

typedef struct fnd_gfx_pipeline fnd_gfx_pipeline;
fnd_gfx_pipeline* fnd_gfx_create_pipeline(fnd_gfx_hardware*, const fnd_gfx_pipeline_create_info* info);
void fnd_gfx_free_pipeline(fnd_gfx_pipeline*);

// ===========================
// Window

typedef struct fnd_gfx_window_create_info {
    const char* title;          // desired window title
    uint32_t    width;          // desired window width
    uint32_t    height;         // desired window height
    uint32_t    image_count;    // desired swapchain images
} fnd_gfx_window_create_info;

typedef struct fnd_gfx_window fnd_gfx_window;
fnd_gfx_window* fnd_gfx_create_window(fnd_gfx_hardware*, const fnd_gfx_window_create_info* info);
void fnd_gfx_free_window(fnd_gfx_window*);

int  fnd_gfx_window_query_shall_close(fnd_gfx_window*);
int  fnd_gfx_window_query_is_focused (fnd_gfx_window*);
void fnd_gfx_window_query_cursor_pos (fnd_gfx_window*, int* xpos, int* ypos);
void fnd_gfx_window_query_input      (fnd_gfx_window*, int* left_pressed, int* right_pressed, float* scroll);
void fnd_gfx_window_query_size       (fnd_gfx_window*, uint32_t* width, uint32_t* height);    // swapchain size, 0 when minimized

// Polls input and acquires an image, signal_timeline reaches signal_value once the image can be rendered.
// Use a timeline signaled only by acquires: acquires may complete before earlier rendering does.
// Returns 0 when no image is available this frame (minimized, swapchain rebuilt, failure); returns at once, so sleep before retrying.
// Acquired image starts in fnd_gfx_use_none and must be in fnd_gfx_use_present when presented.
int fnd_gfx_window_acquire(fnd_gfx_window*, fnd_gfx_timeline* signal_timeline, uint64_t signal_value, uint32_t* out_index);

typedef struct fnd_gfx_present_info {
    uint32_t                    image_index;
    uint32_t                    wait_count;
    fnd_gfx_timeline* const*    wait_timelines;
    const uint64_t*             wait_values;
} fnd_gfx_present_info;

int fnd_gfx_window_present(fnd_gfx_window*, const fnd_gfx_present_info* info);

// valid until next acquire
fnd_gfx_texture*        fnd_gfx_window_query_image (fnd_gfx_window*, uint32_t image_index);
fnd_gfx_texture_format  fnd_gfx_window_query_format(fnd_gfx_window*);

// ===========================
// General Commands (cmd)
// Only inside recorder callback, on the list it received

// Declare resource use change, orders accesses and changes texture layout
void fnd_gfx_cmd_use_buffer (fnd_gfx_commands*, fnd_gfx_buffer*,  fnd_gfx_use before, fnd_gfx_use after);
void fnd_gfx_cmd_use_texture(fnd_gfx_commands*, fnd_gfx_texture*, fnd_gfx_use before, fnd_gfx_use after);

// Shader constants, offset and bytes multiple of 4, compute and graphics domains
void fnd_gfx_cmd_write_constants(fnd_gfx_commands*, uint32_t offset, uint32_t bytes, const void* data);

// ===========================
// Transfer Commands (tcmd)
// Only inside recorder callback, on the list it received

typedef struct fnd_gfx_texture_region {
    uint32_t                    mip_level;
    uint32_t                    array_layer;
    fnd_gfx_texture_dimensions  offset;
    fnd_gfx_texture_dimensions  size;
} fnd_gfx_texture_region;

void fnd_gfx_tcmd_copy_staging_to_buffer(
    fnd_gfx_commands*   commands,
    fnd_gfx_staging*    source,
    fnd_gfx_buffer*     target,
    uint64_t            source_offset,
    uint64_t            target_offset,
    uint64_t            bytes
);

void fnd_gfx_tcmd_copy_buffer_to_staging(
    fnd_gfx_commands*   commands,
    fnd_gfx_buffer*     source,
    fnd_gfx_staging*    target,
    uint64_t            source_offset,
    uint64_t            target_offset,
    uint64_t            bytes
);

void fnd_gfx_tcmd_copy_buffer_to_buffer(
    fnd_gfx_commands*   commands,
    fnd_gfx_buffer*     source,
    fnd_gfx_buffer*     target,
    uint64_t            source_offset,
    uint64_t            target_offset,
    uint64_t            bytes
);

// staging data is tightly packed
void fnd_gfx_tcmd_copy_staging_to_texture(
    fnd_gfx_commands*       commands,
    fnd_gfx_staging*        source,
    fnd_gfx_texture*        target,
    uint64_t                source_offset,
    fnd_gfx_texture_region  target_region
);

void fnd_gfx_tcmd_copy_texture_to_staging(
    fnd_gfx_commands*       commands,
    fnd_gfx_texture*        source,
    fnd_gfx_staging*        target,
    fnd_gfx_texture_region  source_region,
    uint64_t                target_offset
);

// ===========================
// Graphics Commands (gcmd)
// Only inside recorder callback, on the list it received

typedef struct fnd_gfx_gcmd_rendering_attachment_info {
    fnd_gfx_texture*    texture;        // mip 0, layer 0 is rendered
    fnd_gfx_load_op     load_op;
    fnd_gfx_store_op    store_op;
    fnd_gfx_color       clear_color;    // color attachments
    float               clear_depth;    // depth stencil attachment
    uint32_t            clear_stencil;  // depth stencil attachment
} fnd_gfx_gcmd_rendering_attachment_info;

typedef struct fnd_gfx_gcmd_rendering_info {
    uint32_t                                        area_offset_x, area_offset_y;
    uint32_t                                        area_width, area_height;
    uint32_t                                        color_attachments_count;
    const fnd_gfx_gcmd_rendering_attachment_info*   color_attachments;
    const fnd_gfx_gcmd_rendering_attachment_info*   depth_stencil_attachment;   // nullable
} fnd_gfx_gcmd_rendering_info;

void fnd_gfx_gcmd_begin_rendering (fnd_gfx_commands*, const fnd_gfx_gcmd_rendering_info* info);
void fnd_gfx_gcmd_finish_rendering(fnd_gfx_commands*);

void fnd_gfx_gcmd_bind_graphics_pipeline(fnd_gfx_commands*, fnd_gfx_pipeline* pipeline);

void fnd_gfx_gcmd_draw(
    fnd_gfx_commands*   commands,
    uint32_t            vertices_base,
    uint32_t            vertices_count,
    uint32_t            instances_base,
    uint32_t            instances_count
);

void fnd_gfx_gcmd_set_scissors(
    fnd_gfx_commands*   commands,
    uint32_t root_x,    uint32_t root_y,
    uint32_t width,     uint32_t height
);

void fnd_gfx_gcmd_set_viewport(
    fnd_gfx_commands*   commands,
    int32_t  root_x,    int32_t  root_y,
    uint32_t width,     uint32_t height
);

// ===========================
// Helpers

static inline uint64_t fnd_gfx_texture_format_get_pixel_bytes(fnd_gfx_texture_format format) {
    switch (format) {
        case fnd_gfx_texture_format_undefined:              return 0;
        case fnd_gfx_texture_format_r8_unorm:               return 1;
        case fnd_gfx_texture_format_rg8_unorm:              return 2;
        case fnd_gfx_texture_format_rgba8_unorm:            return 4;
        case fnd_gfx_texture_format_rgba8_srgb:             return 4;
        case fnd_gfx_texture_format_bgra8_unorm:            return 4;
        case fnd_gfx_texture_format_bgra8_srgb:             return 4;
        case fnd_gfx_texture_format_r16_float:              return 2;
        case fnd_gfx_texture_format_rg16_float:             return 4;
        case fnd_gfx_texture_format_rgba16_float:           return 8;
        case fnd_gfx_texture_format_r32_float:              return 4;
        case fnd_gfx_texture_format_rg32_float:             return 8;
        case fnd_gfx_texture_format_rgba32_float:           return 16;
        case fnd_gfx_texture_format_depth16_unorm:          return 2;
        case fnd_gfx_texture_format_depth24_unorm_stencil8: return 4;   // depth aspect copies
        case fnd_gfx_texture_format_depth32_float:          return 4;
    } return 0;
}

#endif

#ifdef FUNDATIO_GRAPHICS_IMPL
#ifdef FUNDATIO_GRAPHICS_VULKAN

// ===========================
// Dependency

#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "../../../depedency/volk/volk.h"
#include "../../../depedency/volk/volk.c"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "fundatio/algorithm/partitioner.h"
#include "fundatio/platform/threads.h"

// ===========================
// Config

#define LIBRARY_MAX_DEVICES         16
#define LIBRARY_MAX_EXTENSIONS      16
#define HARDWARE_MAX_FAMILIES       16
#define HARDWARE_MAX_WORK_GROUPS    256                     // covers entire uint8_t range
#define HARDWARE_COMMAND_ALLOCATORS 256                     // covers entire uint8_t range
#define HARDWARE_POOL_BYTES         ((VkDeviceSize)64 << 20)
#define WINDOW_MAX_IMAGES           8
#define WINDOW_ACQUIRE_SLOTS        (WINDOW_MAX_IMAGES + 1)

#ifdef FUNDATIO_GRAPHICS_VALIDATE
    static const char* const validation_layers[] = {"VK_LAYER_KHRONOS_validation"};
    static const uint32_t    validation_layers_count = 1;
#else
    static const char* const* const validation_layers = NULL;
    static const uint32_t           validation_layers_count = 0;
#endif

static const fnd_thr_mutex_create_info mutex_create_info; // zero initialized

static fnd_thr_mutex* create_mutex(void)            { return fnd_thr_create_mutex(&mutex_create_info); }
static void           free_mutex(fnd_thr_mutex* m)  { if (m) fnd_thr_free_mutex(m); }

static uint32_t min_u32(uint32_t l, uint32_t r) { return l < r ? l : r; }
static uint32_t max_u32(uint32_t l, uint32_t r) { return l > r ? l : r; }

// ===========================
// Conversions

#define TABLE_HAS(table, value) ((uint32_t)(value) < sizeof(table) / sizeof(*(table)))
#define TABLE(table, value)     (assert(TABLE_HAS(table, value)), (table)[(value)])

static const VkFormat vk_formats[] = {
    VK_FORMAT_UNDEFINED,
    VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB,
    VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB,
    VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT,
    VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT,
    VK_FORMAT_D16_UNORM, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT,
};

static const VkDescriptorType vk_descriptor_types[] = {
    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
};

static const VkFilter               vk_filters[]        = {VK_FILTER_NEAREST, VK_FILTER_LINEAR};
static const VkSamplerMipmapMode    vk_mipmap_modes[]   = {VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_MIPMAP_MODE_LINEAR};
static const VkSamplerAddressMode   vk_wrappings[]      = {
    VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
    VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
};
static const VkShaderStageFlagBits  vk_shader_stages[]  = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT};
static const VkPrimitiveTopology    vk_topologies[]     = {
    VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
};
static const VkCullModeFlags        vk_cull_modes[]     = {VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT, VK_CULL_MODE_FRONT_AND_BACK};
static const VkPolygonMode          vk_fill_modes[]     = {VK_POLYGON_MODE_FILL, VK_POLYGON_MODE_LINE};
static const VkBlendOp              vk_blend_ops[]      = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
static const VkBlendFactor          vk_blend_factors[]  = {
    VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE,
    VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
    VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
    VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
    VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
    VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
};
static const VkCompareOp            vk_compare_ops[]    = {
    VK_COMPARE_OP_LESS, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_GREATER_OR_EQUAL,
    VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_NEVER, VK_COMPARE_OP_ALWAYS,
};
static const VkAttachmentLoadOp     vk_load_ops[]       = {VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_LOAD_OP_DONT_CARE};
static const VkAttachmentStoreOp    vk_store_ops[]      = {VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_STORE_OP_DONT_CARE};

static fnd_gfx_texture_format fnd_format_from_vk(VkFormat format) {
    for (uint32_t i = 1; i < sizeof(vk_formats) / sizeof(*vk_formats); i++) {
        if (vk_formats[i] == format) return (fnd_gfx_texture_format)i;
    } return fnd_gfx_texture_format_undefined;
}

static VkImageAspectFlags format_aspects(fnd_gfx_texture_format format) {
    switch (format) {
    case fnd_gfx_texture_format_depth16_unorm:
    case fnd_gfx_texture_format_depth32_float:          return VK_IMAGE_ASPECT_DEPTH_BIT;
    case fnd_gfx_texture_format_depth24_unorm_stencil8: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default:                                            return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

// ===========================
// Library

struct fnd_gfx_library {
    VkInstance                  instance;
    int                         windowing;
    uint32_t                    device_count;
    VkPhysicalDevice            devices   [LIBRARY_MAX_DEVICES];
    VkPhysicalDeviceProperties  properties[LIBRARY_MAX_DEVICES];
};

static fnd_gfx_library* live_library = NULL;
static int              volk_loaded  = 0;

static int instance_extension_available(const char* name) {
    uint32_t count = 0; if (vkEnumerateInstanceExtensionProperties(NULL, &count, NULL) != VK_SUCCESS) return 0;
    VkExtensionProperties* extensions = malloc(count * sizeof(VkExtensionProperties)); if (!extensions) return 0;

    int found = 0;
    if (vkEnumerateInstanceExtensionProperties(NULL, &count, extensions) == VK_SUCCESS) {
        for (uint32_t i = 0; i < count && !found; i++) found = strcmp(extensions[i].extensionName, name) == 0;
    }
    free(extensions); return found;
}

fnd_gfx_library* fnd_gfx_create_library(const fnd_gfx_library_create_info* info) {
    if (live_library) return NULL; // one library at a time

    if (!volk_loaded) {
        if (volkInitialize() != VK_SUCCESS) return NULL;
        volk_loaded = 1;
    }
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3) return NULL;

    fnd_gfx_library* library = calloc(1, sizeof(fnd_gfx_library));
    if (!library) return NULL;

    const char*           extensions[LIBRARY_MAX_EXTENSIONS];
    uint32_t              extensions_count = 0;
    VkInstanceCreateFlags flags = 0;

    // Windowing platform
    if (info->enable_windowing) {
    #if GLFW_VERSION_MAJOR * 100 + GLFW_VERSION_MINOR >= 304
        glfwInitVulkanLoader(vkGetInstanceProcAddr);
    #endif
        if (!glfwInit()) goto _fail;
        library->windowing = 1;
        if (!glfwVulkanSupported()) goto _fail;

        uint32_t platform_count = 0; const char** platform_names = glfwGetRequiredInstanceExtensions(&platform_count);
        if (!platform_names || platform_count >= LIBRARY_MAX_EXTENSIONS) goto _fail;
        for (uint32_t i = 0; i < platform_count; i++) extensions[extensions_count++] = platform_names[i];
    }

    // Portability drivers (MoltenVK) are only listed on request
    if (instance_extension_available(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        extensions[extensions_count++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
        flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }

    if (vkCreateInstance(&(VkInstanceCreateInfo){
        .sType                      = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .flags                      = flags,
        .pApplicationInfo           = &(VkApplicationInfo){
            .sType          = VK_STRUCTURE_TYPE_APPLICATION_INFO,
            .pEngineName    = "fundatio",
            .apiVersion     = VK_API_VERSION_1_3,
        },
        .enabledLayerCount          = validation_layers_count,
        .ppEnabledLayerNames        = validation_layers,
        .enabledExtensionCount      = extensions_count,
        .ppEnabledExtensionNames    = extensions,
    }, NULL, &library->instance) != VK_SUCCESS) goto _fail;
    volkLoadInstance(library->instance);

    // Cache devices, VK_INCOMPLETE truncates to LIBRARY_MAX_DEVICES
    library->device_count = LIBRARY_MAX_DEVICES;
    VkResult result = vkEnumeratePhysicalDevices(library->instance, &library->device_count, library->devices);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) goto _fail;
    for (uint32_t i = 0; i < library->device_count; i++) vkGetPhysicalDeviceProperties(library->devices[i], &library->properties[i]);

    live_library = library;
    return library;

_fail: fnd_gfx_free_library(library); return NULL;
}

void fnd_gfx_free_library(fnd_gfx_library* library) {
    if (!library) return;
    if (library->instance) vkDestroyInstance(library->instance, NULL);
    if (library->windowing) glfwTerminate();
    if (live_library == library) live_library = NULL;
    free(library);
}

uint32_t fnd_gfx_library_query_hardware_count(fnd_gfx_library* library) {
    return library ? library->device_count : 0;
}

const char* fnd_gfx_library_query_hardware_name(fnd_gfx_library* library, uint32_t index) {
    if (!library || index >= library->device_count) return NULL;
    return library->properties[index].deviceName;
}

// ===========================
// Physical Device Queries

typedef struct device_features {
    VkPhysicalDeviceFeatures2           core;
    VkPhysicalDeviceVulkan12Features    v12;
    VkPhysicalDeviceVulkan13Features    v13;
} device_features;

// chain is self referencing, features must not be moved
static void init_device_features(device_features* features) {
    *features = (device_features){
        .core = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2},
        .v12  = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES},
        .v13  = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES},
    };
    features->core.pNext = &features->v12;
    features->v12.pNext  = &features->v13;
}

static int device_extension_available(VkPhysicalDevice device, const char* name) {
    uint32_t count = 0; if (vkEnumerateDeviceExtensionProperties(device, NULL, &count, NULL) != VK_SUCCESS) return 0;
    VkExtensionProperties* extensions = malloc(count * sizeof(VkExtensionProperties)); if (!extensions) return 0;

    int found = 0;
    if (vkEnumerateDeviceExtensionProperties(device, NULL, &count, extensions) == VK_SUCCESS) {
        for (uint32_t i = 0; i < count && !found; i++) found = strcmp(extensions[i].extensionName, name) == 0;
    }
    free(extensions); return found;
}

// Base requirements, dynamic rendering, synchronization2 and timelines are core 1.3
int fnd_gfx_library_query_hardware_supported(fnd_gfx_library* library, uint32_t index) {
    if (!library || index >= library->device_count) return 0;
    if (library->properties[index].apiVersion < VK_API_VERSION_1_3) return 0;

    device_features f; init_device_features(&f);
    vkGetPhysicalDeviceFeatures2(library->devices[index], &f.core);

    return f.v12.runtimeDescriptorArray
        && f.v12.descriptorBindingPartiallyBound
        && f.v12.descriptorBindingUpdateUnusedWhilePending
        && f.v12.descriptorBindingStorageBufferUpdateAfterBind
        && f.v12.descriptorBindingSampledImageUpdateAfterBind
        && f.v12.shaderStorageBufferArrayNonUniformIndexing
        && f.v12.shaderSampledImageArrayNonUniformIndexing;
}

static uint32_t query_families(VkPhysicalDevice device, VkQueueFamilyProperties families[HARDWARE_MAX_FAMILIES]) {
    uint32_t count = HARDWARE_MAX_FAMILIES;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families);
    return count;
}

int fnd_gfx_library_query_hardware_windowing_support(fnd_gfx_library* library, uint32_t index) {
    if (!library || !library->windowing || index >= library->device_count) return 0;
    VkPhysicalDevice device = library->devices[index];
    if (!device_extension_available(device, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) return 0;

    VkQueueFamilyProperties families[HARDWARE_MAX_FAMILIES];
    uint32_t families_count = query_families(device, families);
    for (uint32_t f = 0; f < families_count; f++) {
        if (glfwGetPhysicalDevicePresentationSupport(library->instance, device, f)) return 1;
    }
    return 0;
}

// Dedicated family per domain, UINT32_MAX if none
static void find_dedicated_families(const VkQueueFamilyProperties* families, uint32_t count, uint32_t out[fnd_gfx_command_domain_count]) {
    for (uint32_t d = 0; d < fnd_gfx_command_domain_count; d++) out[d] = UINT32_MAX;
    for (uint32_t i = 0; i < count; i++) {
        VkQueueFlags flags = families[i].queueFlags;
        int g = (flags & VK_QUEUE_GRAPHICS_BIT) != 0;
        int c = (flags & VK_QUEUE_COMPUTE_BIT)  != 0;
        int t = (flags & VK_QUEUE_TRANSFER_BIT) != 0;
        uint32_t domain = g ? fnd_gfx_command_domain_graphics : c ? fnd_gfx_command_domain_compute : t ? fnd_gfx_command_domain_transfer : UINT32_MAX;
        if (domain != UINT32_MAX && out[domain] == UINT32_MAX) out[domain] = i;
    }
}

// Domains fall back to more capable families: transfer -> compute -> graphics
static uint32_t domain_family(const uint32_t dedicated[fnd_gfx_command_domain_count], fnd_gfx_command_domain domain) {
    for (uint32_t d = domain; d < fnd_gfx_command_domain_count; d++) if (dedicated[d] != UINT32_MAX) return dedicated[d];
    return UINT32_MAX;
}

uint8_t fnd_gfx_library_query_hardware_concurrent_work_groups(fnd_gfx_library* library, uint32_t index, fnd_gfx_command_domain domain) {
    if (!library || index >= library->device_count || domain >= fnd_gfx_command_domain_count) return 0;
    VkQueueFamilyProperties families[HARDWARE_MAX_FAMILIES];
    uint32_t families_count = query_families(library->devices[index], families);

    uint32_t dedicated[fnd_gfx_command_domain_count]; find_dedicated_families(families, families_count, dedicated);
    uint32_t family = domain_family(dedicated, domain);
    return family == UINT32_MAX ? 0 : (uint8_t)min_u32(families[family].queueCount, 255);
}

// ===========================
// Hardware

typedef struct hardware_queue {
    VkQueue         queue;
    fnd_thr_mutex*  mutex;      // queue access is externally synchronized
} hardware_queue;

typedef struct memory_pool {
    VkDeviceMemory          memory;
    void*                   mapped;         // persistent mapping of host visible memory
    fnd_par_partitioner*    partitioner;
    struct memory_pool*     next;
} memory_pool;

typedef struct memory_allocator {
    fnd_thr_mutex*  mutex;
    memory_pool*    first_pool;
} memory_allocator;

typedef struct memory_allocation {
    memory_allocator*   allocator;
    memory_pool*        pool;
    fnd_par_partition*  partition;
    VkDeviceSize        offset;
} memory_allocation;

// Buffers and images live in separate pools, so bufferImageGranularity never applies
typedef enum memory_kind {
    memory_kind_linear,
    memory_kind_optimal,
    memory_kind_count
} memory_kind;

typedef struct bind_cache {
    uint32_t mask;                                  // bit[resource type] -> bound
    uint32_t indices[fnd_gfx_resource_type_count];
} bind_cache;

struct fnd_gfx_hardware {
    fnd_gfx_library*                    library;
    VkPhysicalDevice                    physical_device;
    VkPhysicalDeviceLimits              limits;
    VkPhysicalDeviceMemoryProperties    memory_properties;
    VkDevice                            device;
    int                                 feature_wireframe;
    int                                 feature_depth_clamp;
    int                                 feature_cube_array;

    // Queues, set at creation
    uint32_t            queue_count;
    hardware_queue*     queues;
    uint32_t            domain_family   [fnd_gfx_command_domain_count];    // UINT32_MAX when disabled
    uint8_t             work_group_count[fnd_gfx_command_domain_count];
    VkExtent3D          copy_granularity[fnd_gfx_command_domain_count];    // minImageTransferGranularity of domain family
    hardware_queue*     work_group_queue[fnd_gfx_command_domain_count][HARDWARE_MAX_WORK_GROUPS];
    hardware_queue*     present_queue;                                      // aliases a work group queue or is separate
    uint32_t            present_family;
    uint32_t            sharing_count;                                      // distinct domain families
    uint32_t            sharing_families[fnd_gfx_command_domain_count];

    // Command pools per (aindex, domain), synchronized by contract
    VkCommandPool       command_pools[HARDWARE_COMMAND_ALLOCATORS][fnd_gfx_command_domain_count];

    // Memory allocators per (type, kind)
    memory_allocator    memory_allocators[VK_MAX_MEMORY_TYPES][memory_kind_count];

    // Shader access, one bindless set shared by every pipeline
    VkDescriptorSetLayout   descriptor_layout;
    VkDescriptorPool        descriptor_pool;
    VkDescriptorSet         descriptor_set;
    VkPipelineLayout        pipeline_layout;
    fnd_thr_mutex*          bindless_mutex;                                 // guards free stacks, set writes and bind caches
    uint32_t*               bindless_free;                                  // free index stacks, one block
    uint32_t                bindless_free_offset[fnd_gfx_resource_type_count];
    uint32_t                bindless_free_count [fnd_gfx_resource_type_count];
};

static VkSharingMode hardware_sharing_mode(const fnd_gfx_hardware* hardware) {
    return hardware->sharing_count > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
}

static int queue_submit(hardware_queue* queue, const VkSubmitInfo2* submit) {
    fnd_thr_mutex_lock(queue->mutex);
    VkResult result = vkQueueSubmit2(queue->queue, 1, submit, VK_NULL_HANDLE);
    fnd_thr_mutex_unlock(queue->mutex);
    return result == VK_SUCCESS;
}

static int check_resource_limits(VkPhysicalDevice device, const uint32_t limit[fnd_gfx_resource_type_count]) {
    VkPhysicalDeviceVulkan12Properties p = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    vkGetPhysicalDeviceProperties2(device, &(VkPhysicalDeviceProperties2){
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p
    });

    uint64_t resources = (uint64_t)limit[fnd_gfx_resource_type_uniform_buffer] + limit[fnd_gfx_resource_type_storage_buffer]
                       + limit[fnd_gfx_resource_type_sampled_texture] + limit[fnd_gfx_resource_type_storage_texture];

    return limit[fnd_gfx_resource_type_uniform_buffer]  <= p.maxPerStageDescriptorUpdateAfterBindUniformBuffers
        && limit[fnd_gfx_resource_type_storage_buffer]  <= p.maxPerStageDescriptorUpdateAfterBindStorageBuffers
        && limit[fnd_gfx_resource_type_sampled_texture] <= p.maxPerStageDescriptorUpdateAfterBindSampledImages
        && limit[fnd_gfx_resource_type_storage_texture] <= p.maxPerStageDescriptorUpdateAfterBindStorageImages
        && limit[fnd_gfx_resource_type_sampler]         <= p.maxPerStageDescriptorUpdateAfterBindSamplers
        && resources                                    <= p.maxPerStageUpdateAfterBindResources;
}

typedef struct queue_plan {
    uint32_t family_count;
    uint32_t family_queues[HARDWARE_MAX_FAMILIES];          // queues created per family
    uint32_t domain_family[fnd_gfx_command_domain_count];   // UINT32_MAX when disabled
    uint32_t present_family;                                // UINT32_MAX without windowing
} queue_plan;

static int plan_queues(fnd_gfx_library* library, VkPhysicalDevice device, const fnd_gfx_hardware_create_info* info, queue_plan* plan) {
    VkQueueFamilyProperties families[HARDWARE_MAX_FAMILIES];
    *plan = (queue_plan){.family_count = query_families(device, families), .present_family = UINT32_MAX};

    uint32_t dedicated[fnd_gfx_command_domain_count];
    find_dedicated_families(families, plan->family_count, dedicated);

    // Domains, family queues = max over its domains of min(work groups, available)
    for (uint32_t d = 0; d < fnd_gfx_command_domain_count; d++) {
        plan->domain_family[d] = UINT32_MAX;
        if (info->work_groups_per_domain[d] == 0) continue;

        uint32_t f = domain_family(dedicated, (fnd_gfx_command_domain)d);
        if (f == UINT32_MAX) return 0;

        plan->domain_family[d] = f;
        plan->family_queues[f] = max_u32(plan->family_queues[f], min_u32(info->work_groups_per_domain[d], families[f].queueCount));
    }

    // Presentation, prefer graphics family, then any used family, then any family
    if (info->enable_windowing) {
        int best_score = 0;
        for (uint32_t f = 0; f < plan->family_count; f++) {
            if (!glfwGetPhysicalDevicePresentationSupport(library->instance, device, f)) continue;
            int score = f == plan->domain_family[fnd_gfx_command_domain_graphics] ? 3 : plan->family_queues[f] ? 2 : 1;
            if (score > best_score) { best_score = score; plan->present_family = f; }
        }
        if (plan->present_family == UINT32_MAX) return 0;
        plan->family_queues[plan->present_family] = max_u32(plan->family_queues[plan->present_family], 1);
    }

    return 1;
}

static int  hardware_init_memory(fnd_gfx_hardware* hardware);
static void hardware_free_memory(fnd_gfx_hardware* hardware);
static int  hardware_init_shader_access(fnd_gfx_hardware* hardware, const uint32_t limit[fnd_gfx_resource_type_count]);
static void hardware_free_shader_access(fnd_gfx_hardware* hardware);

fnd_gfx_hardware* fnd_gfx_create_hardware(fnd_gfx_library* library, const fnd_gfx_hardware_create_info* info) {
    uint32_t index = info->hardware_index;
    if (!fnd_gfx_library_query_hardware_supported(library, index)) return NULL;
    if (info->enable_windowing && !fnd_gfx_library_query_hardware_windowing_support(library, index)) return NULL;

    VkPhysicalDevice physical_device = library->devices[index];
    if (!check_resource_limits(physical_device, info->shader_resources_limit)) return NULL;

    fnd_gfx_hardware* hardware = calloc(1, sizeof(fnd_gfx_hardware));
    if (!hardware) return NULL;
    hardware->library           = library;
    hardware->physical_device   = physical_device;
    hardware->limits            = library->properties[index].limits;
    vkGetPhysicalDeviceMemoryProperties(physical_device, &hardware->memory_properties);

    // Features
    device_features supported; init_device_features(&supported);
    vkGetPhysicalDeviceFeatures2(physical_device, &supported.core);

    device_features enabled; init_device_features(&enabled);
    enabled.v12.timelineSemaphore                               = VK_TRUE;
    enabled.v12.runtimeDescriptorArray                          = VK_TRUE;
    enabled.v12.descriptorBindingPartiallyBound                 = VK_TRUE;
    enabled.v12.descriptorBindingUpdateUnusedWhilePending       = VK_TRUE;
    enabled.v12.descriptorBindingStorageBufferUpdateAfterBind   = VK_TRUE;
    enabled.v12.descriptorBindingSampledImageUpdateAfterBind    = VK_TRUE;
    enabled.v12.shaderStorageBufferArrayNonUniformIndexing      = VK_TRUE;
    enabled.v12.shaderSampledImageArrayNonUniformIndexing       = VK_TRUE;
    enabled.v13.dynamicRendering                                = VK_TRUE;
    enabled.v13.synchronization2                                = VK_TRUE;

    // Required only when used
    if (info->shader_resources_limit[fnd_gfx_resource_type_uniform_buffer]) {
        if (!supported.v12.descriptorBindingUniformBufferUpdateAfterBind) goto _fail;
        enabled.v12.descriptorBindingUniformBufferUpdateAfterBind = VK_TRUE;
    }
    if (info->shader_resources_limit[fnd_gfx_resource_type_storage_texture]) {
        if (!supported.v12.descriptorBindingStorageImageUpdateAfterBind) goto _fail;
        enabled.v12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
    }

    // Optional, checked by objects using them
    enabled.core.features.fillModeNonSolid  = hardware->feature_wireframe   = supported.core.features.fillModeNonSolid;
    enabled.core.features.depthClamp        = hardware->feature_depth_clamp = supported.core.features.depthClamp;
    enabled.core.features.imageCubeArray    = hardware->feature_cube_array  = supported.core.features.imageCubeArray;

    // Queues
    queue_plan plan; if (!plan_queues(library, physical_device, info, &plan)) goto _fail;

    float                   priorities[HARDWARE_MAX_WORK_GROUPS];
    VkDeviceQueueCreateInfo queue_infos[HARDWARE_MAX_FAMILIES];
    uint32_t                queue_infos_count = 0;
    uint32_t                family_offset[HARDWARE_MAX_FAMILIES];

    for (uint32_t i = 0; i < HARDWARE_MAX_WORK_GROUPS; i++) priorities[i] = 1.0f;
    for (uint32_t f = 0; f < plan.family_count; f++) {
        if (!plan.family_queues[f]) continue;
        family_offset[f] = hardware->queue_count;
        hardware->queue_count += plan.family_queues[f];
        queue_infos[queue_infos_count++] = (VkDeviceQueueCreateInfo){
            .sType              = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex   = f,
            .queueCount         = plan.family_queues[f],
            .pQueuePriorities   = priorities,
        };
    }
    if (hardware->queue_count == 0) goto _fail;    // no work groups requested

    // Device
    const char* extensions[2]; uint32_t extensions_count = 0;
    if (info->enable_windowing) extensions[extensions_count++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (device_extension_available(physical_device, "VK_KHR_portability_subset")) extensions[extensions_count++] = "VK_KHR_portability_subset";

    if (vkCreateDevice(physical_device, &(VkDeviceCreateInfo){
        .sType                      = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext                      = &enabled.core,
        .queueCreateInfoCount       = queue_infos_count,
        .pQueueCreateInfos          = queue_infos,
        .enabledExtensionCount      = extensions_count,
        .ppEnabledExtensionNames    = extensions,
    }, NULL, &hardware->device) != VK_SUCCESS) goto _fail;

    // Pull queues
    hardware->queues = calloc(hardware->queue_count, sizeof(hardware_queue));
    if (!hardware->queues) goto _fail;
    for (uint32_t f = 0; f < plan.family_count; f++) {
        for (uint32_t q = 0; q < plan.family_queues[f]; q++) {
            hardware_queue* queue = &hardware->queues[family_offset[f] + q];
            vkGetDeviceQueue(hardware->device, f, q, &queue->queue);
            if (!(queue->mutex = create_mutex())) goto _fail;
        }
    }

    // Map work groups to queues, more work groups than queues alias round robin
    VkQueueFamilyProperties families[HARDWARE_MAX_FAMILIES]; query_families(physical_device, families);
    for (uint32_t d = 0; d < fnd_gfx_command_domain_count; d++) {
        uint32_t f = hardware->domain_family[d] = plan.domain_family[d];
        if (f == UINT32_MAX) continue;

        hardware->copy_granularity[d] = families[f].minImageTransferGranularity;
        hardware->work_group_count[d] = info->work_groups_per_domain[d];
        for (uint32_t g = 0; g < hardware->work_group_count[d]; g++) {
            hardware->work_group_queue[d][g] = &hardware->queues[family_offset[f] + g % plan.family_queues[f]];
        }

        int listed = 0;
        for (uint32_t i = 0; i < hardware->sharing_count; i++) listed |= hardware->sharing_families[i] == f;
        if (!listed) hardware->sharing_families[hardware->sharing_count++] = f;
    }

    hardware->present_family = plan.present_family;
    if (plan.present_family != UINT32_MAX) hardware->present_queue = &hardware->queues[family_offset[plan.present_family]];

    if (!hardware_init_memory(hardware))                                      goto _fail;
    if (!hardware_init_shader_access(hardware, info->shader_resources_limit)) goto _fail;
    return hardware;

_fail: fnd_gfx_free_hardware(hardware); return NULL;
}

void fnd_gfx_free_hardware(fnd_gfx_hardware* hardware) {
    if (!hardware) return;
    if (hardware->device) {
        vkDeviceWaitIdle(hardware->device);
        for (uint32_t a = 0; a < HARDWARE_COMMAND_ALLOCATORS; a++) {
            for (uint32_t d = 0; d < fnd_gfx_command_domain_count; d++) {
                if (hardware->command_pools[a][d]) vkDestroyCommandPool(hardware->device, hardware->command_pools[a][d], NULL);
            }
        }
        hardware_free_shader_access(hardware);
        hardware_free_memory(hardware);
        vkDestroyDevice(hardware->device, NULL);
    }
    for (uint32_t q = 0; q < hardware->queue_count && hardware->queues; q++) free_mutex(hardware->queues[q].mutex);
    free(hardware->queues);
    free(hardware);
}

int fnd_gfx_hardware_wait_idle(fnd_gfx_hardware* hardware) {
    for (uint32_t q = 0; q < hardware->queue_count; q++) fnd_thr_mutex_lock(hardware->queues[q].mutex);
    VkResult result = vkDeviceWaitIdle(hardware->device);
    for (uint32_t q = hardware->queue_count; q > 0; q--) fnd_thr_mutex_unlock(hardware->queues[q - 1].mutex);
    return result == VK_SUCCESS;
}

// ===========================
// Memory Allocation
// Hardware owned, thread safe per (type, kind)

static int hardware_init_memory(fnd_gfx_hardware* hardware) {
    for (uint32_t t = 0; t < hardware->memory_properties.memoryTypeCount; t++) {
        for (uint32_t k = 0; k < memory_kind_count; k++) {
            if (!(hardware->memory_allocators[t][k].mutex = create_mutex())) return 0;
        }
    }
    return 1;
}

static void hardware_free_memory(fnd_gfx_hardware* hardware) {
    for (uint32_t t = 0; t < VK_MAX_MEMORY_TYPES; t++) {
        for (uint32_t k = 0; k < memory_kind_count; k++) {
            memory_allocator* allocator = &hardware->memory_allocators[t][k];
            while (allocator->first_pool) {
                memory_pool* pool = allocator->first_pool; allocator->first_pool = pool->next;
                vkFreeMemory(hardware->device, pool->memory, NULL);    // implicitly unmaps
                fnd_par_free_partitioner(pool->partitioner);
                free(pool);
            }
            free_mutex(allocator->mutex);
        }
    }
}

static memory_pool* create_memory_pool(fnd_gfx_hardware* hardware, uint32_t type, VkDeviceSize min_bytes) {
    VkMemoryType memory_type = hardware->memory_properties.memoryTypes[type];
    VkDeviceSize heap_bytes  = hardware->memory_properties.memoryHeaps[memory_type.heapIndex].size;

    // Pool = max(request, min(default, heap / 8)), small heaps (BAR) are not exhausted by one pool
    VkDeviceSize bytes = heap_bytes / 8 < HARDWARE_POOL_BYTES ? heap_bytes / 8 : HARDWARE_POOL_BYTES;
    if (bytes < min_bytes) bytes = min_bytes;

    memory_pool* pool = calloc(1, sizeof(memory_pool));
    if (!pool) return NULL;

    if (vkAllocateMemory(hardware->device, &(VkMemoryAllocateInfo){
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = bytes, .memoryTypeIndex = type
    }, NULL, &pool->memory) != VK_SUCCESS) goto _fail;

    if (memory_type.propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        if (vkMapMemory(hardware->device, pool->memory, 0, VK_WHOLE_SIZE, 0, &pool->mapped) != VK_SUCCESS) goto _fail;
    }

    pool->partitioner = fnd_par_create_partitioner(&(fnd_par_partitioner_create_info){.memory_bytes = bytes});
    if (!pool->partitioner) goto _fail;
    return pool;

_fail:
    if (pool->memory) vkFreeMemory(hardware->device, pool->memory, NULL);
    free(pool); return NULL;
}

static int allocate_from_type(fnd_gfx_hardware* hardware, uint32_t type, memory_kind kind, VkMemoryRequirements requirements, memory_allocation* out) {
    memory_allocator*  allocator = &hardware->memory_allocators[type][kind];
    fnd_par_partition* partition = NULL;
    memory_pool*       pool      = NULL;

    fnd_thr_mutex_lock(allocator->mutex);

    for (pool = allocator->first_pool; pool; pool = pool->next) {
        partition = fnd_par_partitioner_alloc_partition(pool->partitioner, requirements.size, requirements.alignment);
        if (partition) break;
    }

    if (!partition && (pool = create_memory_pool(hardware, type, requirements.size))) {
        partition = fnd_par_partitioner_alloc_partition(pool->partitioner, requirements.size, requirements.alignment);
        pool->next = allocator->first_pool; allocator->first_pool = pool;
    }

    fnd_thr_mutex_unlock(allocator->mutex);

    if (!partition) return 0;
    *out = (memory_allocation){
        .allocator  = allocator,
        .pool       = pool,
        .partition  = partition,
        .offset     = fnd_par_partition_query_offset(partition),
    };
    return 1;
}

// Tries types with required | preferred flags, then with required flags only
static int hardware_alloc_memory(
    fnd_gfx_hardware* hardware, VkMemoryRequirements requirements, memory_kind kind,
    VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred, memory_allocation* out
) {
    const VkPhysicalDeviceMemoryProperties* properties = &hardware->memory_properties;
    for (int pass = 0; pass < 2; pass++) {
        VkMemoryPropertyFlags flags = pass == 0 ? required | preferred : required;
        for (uint32_t t = 0; t < properties->memoryTypeCount; t++) {
            VkMemoryPropertyFlags type_flags = properties->memoryTypes[t].propertyFlags;
            if (!(requirements.memoryTypeBits & (1u << t)))                     continue;
            if ((type_flags & flags) != flags)                                  continue;
            if (pass == 1 && (type_flags & preferred) == preferred)             continue; // tried in pass 0
            if (allocate_from_type(hardware, t, kind, requirements, out))       return 1;
        }
    }
    return 0;
}

static void hardware_release_memory(memory_allocation* allocation) {
    if (!allocation->allocator) return;
    fnd_thr_mutex_lock(allocation->allocator->mutex);
    fnd_par_partitioner_free_partition(allocation->pool->partitioner, allocation->partition);
    fnd_thr_mutex_unlock(allocation->allocator->mutex);
    *allocation = (memory_allocation){0};
}

// ===========================
// Shader Access
// Hardware owned, thread safe

static int hardware_init_shader_access(fnd_gfx_hardware* hardware, const uint32_t limit[fnd_gfx_resource_type_count]) {
    VkDescriptorSetLayoutBinding    bindings[fnd_gfx_resource_type_count];
    VkDescriptorBindingFlags        flags   [fnd_gfx_resource_type_count];
    VkDescriptorPoolSize            sizes   [fnd_gfx_resource_type_count];
    uint32_t                        sizes_count = 0, total = 0;

    for (uint32_t type = 0; type < fnd_gfx_resource_type_count; type++) {
        flags[type]    = !limit[type] ? 0                                       // unused, its features may be off
                       : VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT
                       | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT
                       | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
        bindings[type] = (VkDescriptorSetLayoutBinding){
            .binding            = type,
            .descriptorType     = vk_descriptor_types[type],
            .descriptorCount    = limit[type],
            .stageFlags         = VK_SHADER_STAGE_ALL,
        };
        if (limit[type]) sizes[sizes_count++] = (VkDescriptorPoolSize){vk_descriptor_types[type], limit[type]};
        hardware->bindless_free_offset[type] = total;
        hardware->bindless_free_count [type] = limit[type];
        total += limit[type];
    }

    if (vkCreateDescriptorSetLayout(hardware->device, &(VkDescriptorSetLayoutCreateInfo){
        .sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext          = &(VkDescriptorSetLayoutBindingFlagsCreateInfo){
            .sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
            .bindingCount   = fnd_gfx_resource_type_count,
            .pBindingFlags  = flags,
        },
        .flags          = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
        .bindingCount   = fnd_gfx_resource_type_count,
        .pBindings      = bindings,
    }, NULL, &hardware->descriptor_layout) != VK_SUCCESS) return 0;

    if (vkCreatePipelineLayout(hardware->device, &(VkPipelineLayoutCreateInfo){
        .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount         = 1,
        .pSetLayouts            = &hardware->descriptor_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges    = &(VkPushConstantRange){VK_SHADER_STAGE_ALL, 0, FND_GFX_MAX_CONSTANTS_BYTES},
    }, NULL, &hardware->pipeline_layout) != VK_SUCCESS) return 0;

    if (!(hardware->bindless_mutex = create_mutex())) return 0;
    if (total == 0) return 1; // no shader resources, no set

    if (vkCreateDescriptorPool(hardware->device, &(VkDescriptorPoolCreateInfo){
        .sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .flags          = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
        .maxSets        = 1,
        .poolSizeCount  = sizes_count,
        .pPoolSizes     = sizes,
    }, NULL, &hardware->descriptor_pool) != VK_SUCCESS) return 0;

    if (vkAllocateDescriptorSets(hardware->device, &(VkDescriptorSetAllocateInfo){
        .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool     = hardware->descriptor_pool,
        .descriptorSetCount = 1,
        .pSetLayouts        = &hardware->descriptor_layout,
    }, &hardware->descriptor_set) != VK_SUCCESS) return 0;

    // Stacks pop lowest index first
    if (!(hardware->bindless_free = malloc(total * sizeof(uint32_t)))) return 0;
    for (uint32_t type = 0; type < fnd_gfx_resource_type_count; type++) {
        uint32_t* stack = hardware->bindless_free + hardware->bindless_free_offset[type];
        for (uint32_t i = 0; i < limit[type]; i++) stack[i] = limit[type] - 1 - i;
    }
    return 1;
}

static void hardware_free_shader_access(fnd_gfx_hardware* hardware) {
    vkDestroyDescriptorPool     (hardware->device, hardware->descriptor_pool,   NULL);
    vkDestroyPipelineLayout     (hardware->device, hardware->pipeline_layout,   NULL);
    vkDestroyDescriptorSetLayout(hardware->device, hardware->descriptor_layout, NULL);
    free_mutex(hardware->bindless_mutex);
    free(hardware->bindless_free);
}

static uint32_t hardware_bind(
    fnd_gfx_hardware* hardware, bind_cache* cache, fnd_gfx_resource_type type,
    const VkDescriptorBufferInfo* buffer_info, const VkDescriptorImageInfo* image_info
) {
    uint32_t index = FND_GFX_INVALID_INDEX;
    fnd_thr_mutex_lock(hardware->bindless_mutex);

    if (cache->mask & (1u << type)) {
        index = cache->indices[type];
    }
    else if (hardware->bindless_free_count[type]) {
        index = hardware->bindless_free[hardware->bindless_free_offset[type] + --hardware->bindless_free_count[type]];

        // Write before publishing index, set writes need external synchronization
        vkUpdateDescriptorSets(hardware->device, 1, &(VkWriteDescriptorSet){
            .sType              = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet             = hardware->descriptor_set,
            .dstBinding         = type,
            .dstArrayElement    = index,
            .descriptorCount    = 1,
            .descriptorType     = vk_descriptor_types[type],
            .pBufferInfo        = buffer_info,
            .pImageInfo         = image_info,
        }, 0, NULL);

        cache->indices[type] = index;
        cache->mask |= 1u << type;
    }

    fnd_thr_mutex_unlock(hardware->bindless_mutex);
    return index;
}

static void hardware_unbind(fnd_gfx_hardware* hardware, bind_cache* cache) {
    if (!cache->mask) return;
    fnd_thr_mutex_lock(hardware->bindless_mutex);
    for (uint32_t type = 0; type < fnd_gfx_resource_type_count; type++) {
        if (!(cache->mask & (1u << type))) continue;
        hardware->bindless_free[hardware->bindless_free_offset[type] + hardware->bindless_free_count[type]++] = cache->indices[type];
    }
    cache->mask = 0;
    fnd_thr_mutex_unlock(hardware->bindless_mutex);
}

// ===========================
// Timeline

struct fnd_gfx_timeline {
    fnd_gfx_hardware*   hardware;
    VkSemaphore         semaphore;
};

fnd_gfx_timeline* fnd_gfx_create_timeline(fnd_gfx_hardware* hardware, const fnd_gfx_timeline_create_info* info) {
    fnd_gfx_timeline* timeline = malloc(sizeof(fnd_gfx_timeline));
    if (!timeline) return NULL;
    *timeline = (fnd_gfx_timeline){.hardware = hardware};

    if (vkCreateSemaphore(hardware->device, &(VkSemaphoreCreateInfo){
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &(VkSemaphoreTypeCreateInfo){
            .sType          = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
            .semaphoreType  = VK_SEMAPHORE_TYPE_TIMELINE,
            .initialValue   = info->initial_value,
        },
    }, NULL, &timeline->semaphore) != VK_SUCCESS) { free(timeline); return NULL; }

    return timeline;
}

void fnd_gfx_free_timeline(fnd_gfx_timeline* timeline) {
    if (!timeline) return;
    vkDestroySemaphore(timeline->hardware->device, timeline->semaphore, NULL);
    free(timeline);
}

int fnd_gfx_timeline_signal(fnd_gfx_timeline* timeline, uint64_t value) {
    return vkSignalSemaphore(timeline->hardware->device, &(VkSemaphoreSignalInfo){
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = timeline->semaphore, .value = value
    }) == VK_SUCCESS;
}

int fnd_gfx_timeline_wait(fnd_gfx_timeline* timeline, uint64_t value) {
    return vkWaitSemaphores(timeline->hardware->device, &(VkSemaphoreWaitInfo){
        .sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .semaphoreCount = 1,
        .pSemaphores    = &timeline->semaphore,
        .pValues        = &value,
    }, UINT64_MAX) == VK_SUCCESS;
}

int fnd_gfx_timeline_query_value(fnd_gfx_timeline* timeline, uint64_t* value) {
    return vkGetSemaphoreCounterValue(timeline->hardware->device, timeline->semaphore, value) == VK_SUCCESS;
}

static void timeline_submit_infos(VkSemaphoreSubmitInfo* out, uint32_t count, fnd_gfx_timeline* const* timelines, const uint64_t* values) {
    for (uint32_t i = 0; i < count; i++) out[i] = (VkSemaphoreSubmitInfo){
        .sType      = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore  = timelines[i]->semaphore,
        .value      = values[i],
        .stageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
    };
}

// ===========================
// Command List

struct fnd_gfx_commands {
    fnd_gfx_hardware*       hardware;
    VkCommandBuffer         buffer;
    fnd_gfx_command_domain  domain;
    uint8_t                 aindex;
};

// Pool slot (aindex, domain) is externally synchronized by contract
static VkCommandPool hardware_command_pool(fnd_gfx_hardware* hardware, fnd_gfx_command_domain domain, uint8_t aindex) {
    VkCommandPool* pool = &hardware->command_pools[aindex][domain];
    if (*pool == VK_NULL_HANDLE && vkCreateCommandPool(hardware->device, &(VkCommandPoolCreateInfo){
        .sType              = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags              = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex   = hardware->domain_family[domain],
    }, NULL, pool) != VK_SUCCESS) *pool = VK_NULL_HANDLE;
    return *pool;
}

fnd_gfx_commands* fnd_gfx_create_commands(fnd_gfx_hardware* hardware, const fnd_gfx_commands_create_info* info) {
    assert(info->record && "Command list needs recorder!");
    fnd_gfx_commands* list = info->parent;

    if (list) {
        // Reuse parent, it must come from the same allocator
        if (list->hardware != hardware || list->domain != info->domain || list->aindex != info->aindex) {
            assert(0 && "Parent of different hardware, domain or allocator!");
            goto _fail;
        }
    }
    else {
        if (info->domain >= fnd_gfx_command_domain_count || hardware->domain_family[info->domain] == UINT32_MAX) return NULL;
        VkCommandPool pool = hardware_command_pool(hardware, info->domain, info->aindex);
        if (!pool) return NULL;

        list = malloc(sizeof(fnd_gfx_commands)); if (!list) return NULL;
        *list = (fnd_gfx_commands){.hardware = hardware, .domain = info->domain, .aindex = info->aindex};

        if (vkAllocateCommandBuffers(hardware->device, &(VkCommandBufferAllocateInfo){
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool        = pool,
            .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        }, &list->buffer) != VK_SUCCESS) { free(list); return NULL; }
    }

    // Begin implicitly resets, lists may be submitted again while pending
    if (vkBeginCommandBuffer(list->buffer, &(VkCommandBufferBeginInfo){
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT,
    }) != VK_SUCCESS) goto _fail;

    // Bindless set stays bound, all pipelines share one layout
    if (list->domain == fnd_gfx_command_domain_graphics && hardware->descriptor_set) {
        vkCmdBindDescriptorSets(
            list->buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, hardware->pipeline_layout,
            0, 1, &hardware->descriptor_set, 0, NULL
        );
    }

    info->record(list, info->params);

    if (vkEndCommandBuffer(list->buffer) != VK_SUCCESS) goto _fail;
    return list;

_fail: fnd_gfx_free_commands(list); return NULL;
}

void fnd_gfx_free_commands(fnd_gfx_commands* list) {
    if (!list) return;
    vkFreeCommandBuffers(list->hardware->device, list->hardware->command_pools[list->aindex][list->domain], 1, &list->buffer);
    free(list);
}

int fnd_gfx_commands_submit(uint32_t count, fnd_gfx_commands* const* lists, const fnd_gfx_submit_info* info) {
    if (count == 0 || count > FND_GFX_MAX_SUBMIT_ITEMS) return 0;
    if (info->wait_count > FND_GFX_MAX_SUBMIT_ITEMS || info->signal_count > FND_GFX_MAX_SUBMIT_ITEMS) return 0;

    fnd_gfx_hardware*      hardware = lists[0]->hardware;
    fnd_gfx_command_domain domain   = lists[0]->domain;
    if (info->work_group >= hardware->work_group_count[domain]) return 0;

    VkCommandBufferSubmitInfo buffers[FND_GFX_MAX_SUBMIT_ITEMS];
    for (uint32_t i = 0; i < count; i++) {
        if (lists[i]->hardware != hardware || lists[i]->domain != domain) return 0;
        buffers[i] = (VkCommandBufferSubmitInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = lists[i]->buffer};
    }

    VkSemaphoreSubmitInfo waits  [FND_GFX_MAX_SUBMIT_ITEMS];
    VkSemaphoreSubmitInfo signals[FND_GFX_MAX_SUBMIT_ITEMS];
    timeline_submit_infos(waits,   info->wait_count,   info->wait_timelines,   info->wait_values);
    timeline_submit_infos(signals, info->signal_count, info->signal_timelines, info->signal_values);

    return queue_submit(hardware->work_group_queue[domain][info->work_group], &(VkSubmitInfo2){
        .sType                      = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount     = info->wait_count,
        .pWaitSemaphoreInfos        = waits,
        .commandBufferInfoCount     = count,
        .pCommandBufferInfos        = buffers,
        .signalSemaphoreInfoCount   = info->signal_count,
        .pSignalSemaphoreInfos      = signals,
    });
}

// ===========================
// Staging

struct fnd_gfx_staging {
    fnd_gfx_hardware*   hardware;
    memory_allocation   allocation;
    VkBuffer            buffer;
    uint64_t            bytes;
};

fnd_gfx_staging* fnd_gfx_create_staging(fnd_gfx_hardware* hardware, const fnd_gfx_staging_create_info* info) {
    if (info->bytes == 0) return NULL;
    fnd_gfx_staging* staging = calloc(1, sizeof(fnd_gfx_staging));
    if (!staging) return NULL;
    *staging = (fnd_gfx_staging){.hardware = hardware, .bytes = info->bytes};

    if (vkCreateBuffer(hardware->device, &(VkBufferCreateInfo){
        .sType                  = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size                   = info->bytes,
        .usage                  = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode            = hardware_sharing_mode(hardware),
        .queueFamilyIndexCount  = hardware->sharing_count,
        .pQueueFamilyIndices    = hardware->sharing_families,
    }, NULL, &staging->buffer) != VK_SUCCESS) goto _fail;

    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(hardware->device, staging->buffer, &requirements);

    if (!hardware_alloc_memory(
        hardware, requirements, memory_kind_linear,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
        &staging->allocation
    )) goto _fail;

    if (vkBindBufferMemory(hardware->device, staging->buffer, staging->allocation.pool->memory, staging->allocation.offset) != VK_SUCCESS) goto _fail;
    return staging;

_fail: fnd_gfx_free_staging(staging); return NULL;
}

void fnd_gfx_free_staging(fnd_gfx_staging* staging) {
    if (!staging) return;
    vkDestroyBuffer(staging->hardware->device, staging->buffer, NULL);
    hardware_release_memory(&staging->allocation);
    free(staging);
}

void* fnd_gfx_staging_query_pointer(fnd_gfx_staging* staging) {
    return (char*)staging->allocation.pool->mapped + staging->allocation.offset;
}

// ===========================
// Buffer

struct fnd_gfx_buffer {
    fnd_gfx_hardware*       hardware;
    memory_allocation       allocation;
    VkBuffer                buffer;
    uint64_t                bytes;
    fnd_gfx_buffer_usage    usage;
    bind_cache              bind_cache;
};

fnd_gfx_buffer* fnd_gfx_create_buffer(fnd_gfx_hardware* hardware, const fnd_gfx_buffer_create_info* info) {
    const fnd_gfx_buffer_usage known = fnd_gfx_buffer_usage_uniform | fnd_gfx_buffer_usage_storage
                                     | fnd_gfx_buffer_usage_copy_source | fnd_gfx_buffer_usage_copy_target;
    if (info->bytes == 0 || info->usage == 0 || (info->usage & ~known)) return NULL;

    fnd_gfx_buffer* buffer = calloc(1, sizeof(fnd_gfx_buffer));
    if (!buffer) return NULL;
    *buffer = (fnd_gfx_buffer){.hardware = hardware, .bytes = info->bytes, .usage = info->usage};

    fnd_gfx_buffer_usage u = info->usage;
    if (vkCreateBuffer(hardware->device, &(VkBufferCreateInfo){
        .sType                  = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size                   = info->bytes,
        .usage                  = (u & fnd_gfx_buffer_usage_uniform     ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : 0)
                                | (u & fnd_gfx_buffer_usage_storage     ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0)
                                | (u & fnd_gfx_buffer_usage_copy_source ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT   : 0)
                                | (u & fnd_gfx_buffer_usage_copy_target ? VK_BUFFER_USAGE_TRANSFER_DST_BIT   : 0),
        .sharingMode            = hardware_sharing_mode(hardware),
        .queueFamilyIndexCount  = hardware->sharing_count,
        .pQueueFamilyIndices    = hardware->sharing_families,
    }, NULL, &buffer->buffer) != VK_SUCCESS) goto _fail;

    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(hardware->device, buffer->buffer, &requirements);

    if (!hardware_alloc_memory(hardware, requirements, memory_kind_linear, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &buffer->allocation)) goto _fail;
    if (vkBindBufferMemory(hardware->device, buffer->buffer, buffer->allocation.pool->memory, buffer->allocation.offset) != VK_SUCCESS) goto _fail;
    return buffer;

_fail: fnd_gfx_free_buffer(buffer); return NULL;
}

void fnd_gfx_free_buffer(fnd_gfx_buffer* buffer) {
    if (!buffer) return;
    hardware_unbind(buffer->hardware, &buffer->bind_cache);
    vkDestroyBuffer(buffer->hardware->device, buffer->buffer, NULL);
    hardware_release_memory(&buffer->allocation);
    free(buffer);
}

uint64_t fnd_gfx_buffer_query_bytes(fnd_gfx_buffer* buffer) {
    return buffer->bytes;
}

uint32_t fnd_gfx_buffer_bind(fnd_gfx_buffer* buffer, fnd_gfx_resource_type type) {
    const VkPhysicalDeviceLimits* limits = &buffer->hardware->limits;
    switch (type) {
    case fnd_gfx_resource_type_uniform_buffer:
        if (!(buffer->usage & fnd_gfx_buffer_usage_uniform) || buffer->bytes > limits->maxUniformBufferRange) return FND_GFX_INVALID_INDEX;
        break;
    case fnd_gfx_resource_type_storage_buffer:
        if (!(buffer->usage & fnd_gfx_buffer_usage_storage) || buffer->bytes > limits->maxStorageBufferRange) return FND_GFX_INVALID_INDEX;
        break;
    default: return FND_GFX_INVALID_INDEX;
    }

    VkDescriptorBufferInfo buffer_info = {.buffer = buffer->buffer, .offset = 0, .range = VK_WHOLE_SIZE};
    return hardware_bind(buffer->hardware, &buffer->bind_cache, type, &buffer_info, NULL);
}

// ===========================
// Texture

struct fnd_gfx_texture {
    fnd_gfx_hardware*           hardware;
    memory_allocation           allocation;
    VkImage                     image;
    VkImageView                 attachment_view;    // mip 0, all layers, all aspects
    VkImageView                 shader_view;        // all mips and layers, single aspect
    fnd_gfx_texture_dimensions  dimensions;
    fnd_gfx_texture_format      format;
    fnd_gfx_texture_usage       usage;
    uint32_t                    mip_levels;
    uint32_t                    layers;
    int                         external;           // window owned
    bind_cache                  bind_cache;
};

static int texture_info_valid(const fnd_gfx_texture_create_info* info) {
    const fnd_gfx_texture_usage known = fnd_gfx_texture_usage_sampled | fnd_gfx_texture_usage_storage
        | fnd_gfx_texture_usage_color_attachment | fnd_gfx_texture_usage_depth_stencil_attachment
        | fnd_gfx_texture_usage_copy_source | fnd_gfx_texture_usage_copy_target;
    const fnd_gfx_texture_usage attachments = fnd_gfx_texture_usage_color_attachment | fnd_gfx_texture_usage_depth_stencil_attachment;
    fnd_gfx_texture_dimensions d = info->dimensions;

    if (info->usage == 0 || (info->usage & ~known))                         return 0;
    if (info->format == fnd_gfx_texture_format_undefined)                   return 0;
    if (!TABLE_HAS(vk_formats, info->format))                               return 0;
    if (!d.width || !d.height || !d.depth)                                  return 0;
    if (!info->array_length || !info->mip_levels)                           return 0;

    switch (info->type) {
    case fnd_gfx_texture_type_1d:       return d.height == 1 && d.depth == 1;
    case fnd_gfx_texture_type_2d:       return d.depth == 1;
    case fnd_gfx_texture_type_3d:       return info->array_length == 1 && !(info->usage & attachments);
    case fnd_gfx_texture_type_cubemap:  return d.depth == 1 && d.width == d.height && info->array_length % 6 == 0;
    default:                            return 0;
    }
}

static VkImageViewType texture_view_type(fnd_gfx_texture_type type, uint32_t layers) {
    switch (type) {
    case fnd_gfx_texture_type_1d:       return layers > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY   : VK_IMAGE_VIEW_TYPE_1D;
    case fnd_gfx_texture_type_3d:       return VK_IMAGE_VIEW_TYPE_3D;
    case fnd_gfx_texture_type_cubemap:  return layers > 6 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
    default:                            return layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY   : VK_IMAGE_VIEW_TYPE_2D;
    }
}

static VkImageView create_view(VkDevice device, VkImage image, VkImageViewType type, VkFormat format, VkImageSubresourceRange range) {
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(device, &(VkImageViewCreateInfo){
        .sType              = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image              = image,
        .viewType           = type,
        .format             = format,
        .subresourceRange   = range,
    }, NULL, &view) != VK_SUCCESS) return VK_NULL_HANDLE;
    return view;
}

fnd_gfx_texture* fnd_gfx_create_texture(fnd_gfx_hardware* hardware, const fnd_gfx_texture_create_info* info) {
    if (!texture_info_valid(info)) return NULL;

    fnd_gfx_texture_usage u      = info->usage;
    VkFormat              format = vk_formats[info->format];
    VkImageAspectFlags    aspect = format_aspects(info->format);
    int                   cube   = info->type == fnd_gfx_texture_type_cubemap;

    VkImageType image_type = info->type == fnd_gfx_texture_type_1d ? VK_IMAGE_TYPE_1D
                           : info->type == fnd_gfx_texture_type_3d ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    VkImageCreateFlags flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    VkImageUsageFlags  usage = (u & fnd_gfx_texture_usage_sampled                  ? VK_IMAGE_USAGE_SAMPLED_BIT                  : 0)
                             | (u & fnd_gfx_texture_usage_storage                  ? VK_IMAGE_USAGE_STORAGE_BIT                  : 0)
                             | (u & fnd_gfx_texture_usage_color_attachment         ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT         : 0)
                             | (u & fnd_gfx_texture_usage_depth_stencil_attachment ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : 0)
                             | (u & fnd_gfx_texture_usage_copy_source              ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT             : 0)
                             | (u & fnd_gfx_texture_usage_copy_target              ? VK_IMAGE_USAGE_TRANSFER_DST_BIT             : 0);

    // Hardware support of format, usage and size
    if (cube && info->array_length > 6 && !hardware->feature_cube_array) return NULL;
    VkImageFormatProperties support;
    if (vkGetPhysicalDeviceImageFormatProperties(
        hardware->physical_device, format, image_type, VK_IMAGE_TILING_OPTIMAL, usage, flags, &support
    ) != VK_SUCCESS) return NULL;
    if (info->mip_levels   > support.maxMipLevels
     || info->array_length > support.maxArrayLayers
     || info->dimensions.width  > support.maxExtent.width
     || info->dimensions.height > support.maxExtent.height
     || info->dimensions.depth  > support.maxExtent.depth) return NULL;

    fnd_gfx_texture* texture = calloc(1, sizeof(fnd_gfx_texture));
    if (!texture) return NULL;
    *texture = (fnd_gfx_texture){
        .hardware   = hardware,
        .dimensions = info->dimensions,
        .format     = info->format,
        .usage      = info->usage,
        .mip_levels = info->mip_levels,
        .layers     = info->array_length,
    };

    if (vkCreateImage(hardware->device, &(VkImageCreateInfo){
        .sType                  = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags                  = flags,
        .imageType              = image_type,
        .format                 = format,
        .extent                 = {info->dimensions.width, info->dimensions.height, info->dimensions.depth},
        .mipLevels              = info->mip_levels,
        .arrayLayers            = info->array_length,
        .samples                = VK_SAMPLE_COUNT_1_BIT,
        .tiling                 = VK_IMAGE_TILING_OPTIMAL,
        .usage                  = usage,
        .sharingMode            = hardware_sharing_mode(hardware),
        .queueFamilyIndexCount  = hardware->sharing_count,
        .pQueueFamilyIndices    = hardware->sharing_families,
        .initialLayout          = VK_IMAGE_LAYOUT_UNDEFINED,
    }, NULL, &texture->image) != VK_SUCCESS) goto _fail;

    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(hardware->device, texture->image, &requirements);
    if (!hardware_alloc_memory(hardware, requirements, memory_kind_optimal, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &texture->allocation)) goto _fail;
    if (vkBindImageMemory(hardware->device, texture->image, texture->allocation.pool->memory, texture->allocation.offset) != VK_SUCCESS) goto _fail;

    if (u & (fnd_gfx_texture_usage_color_attachment | fnd_gfx_texture_usage_depth_stencil_attachment)) {
        VkImageViewType type = info->type == fnd_gfx_texture_type_1d
            ? (info->array_length > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D)
            : (info->array_length > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D);
        texture->attachment_view = create_view(hardware->device, texture->image, type, format,
            (VkImageSubresourceRange){aspect, 0, 1, 0, info->array_length});
        if (!texture->attachment_view) goto _fail;
    }

    if (u & (fnd_gfx_texture_usage_sampled | fnd_gfx_texture_usage_storage)) {
        VkImageAspectFlags shader_aspect = aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : aspect;
        texture->shader_view = create_view(hardware->device, texture->image, texture_view_type(info->type, info->array_length), format,
            (VkImageSubresourceRange){shader_aspect, 0, info->mip_levels, 0, info->array_length});
        if (!texture->shader_view) goto _fail;
    }

    return texture;
_fail: fnd_gfx_free_texture(texture); return NULL;
}

void fnd_gfx_free_texture(fnd_gfx_texture* texture) {
    if (!texture) return;
    if (texture->external) { assert(0 && "Window images are owned by the window!"); return; }

    VkDevice device = texture->hardware->device;
    hardware_unbind(texture->hardware, &texture->bind_cache);
    vkDestroyImageView(device, texture->shader_view,     NULL);
    vkDestroyImageView(device, texture->attachment_view, NULL);
    vkDestroyImage    (device, texture->image,           NULL);
    hardware_release_memory(&texture->allocation);
    free(texture);
}

fnd_gfx_texture_dimensions fnd_gfx_texture_query_dimensions(fnd_gfx_texture* texture) {
    return texture->dimensions;
}

fnd_gfx_texture_format fnd_gfx_texture_query_format(fnd_gfx_texture* texture) {
    return texture->format;
}

uint32_t fnd_gfx_texture_bind(fnd_gfx_texture* texture, fnd_gfx_resource_type type) {
    VkImageLayout layout;
    switch (type) {
    case fnd_gfx_resource_type_sampled_texture:
        if (!(texture->usage & fnd_gfx_texture_usage_sampled)) return FND_GFX_INVALID_INDEX;
        layout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;     // fnd_gfx_use_shader_read
        break;
    case fnd_gfx_resource_type_storage_texture:
        if (!(texture->usage & fnd_gfx_texture_usage_storage)) return FND_GFX_INVALID_INDEX;
        layout = VK_IMAGE_LAYOUT_GENERAL;               // fnd_gfx_use_shader_read_write
        break;
    default: return FND_GFX_INVALID_INDEX;
    }

    VkDescriptorImageInfo image_info = {.imageView = texture->shader_view, .imageLayout = layout};
    return hardware_bind(texture->hardware, &texture->bind_cache, type, NULL, &image_info);
}

// ===========================
// Sampler

struct fnd_gfx_sampler {
    fnd_gfx_hardware*   hardware;
    VkSampler           sampler;
    bind_cache          bind_cache;
};

static int sampler_info_valid(const fnd_gfx_hardware* hardware, const fnd_gfx_sampler_create_info* info) {
    const float max_bias = hardware->limits.maxSamplerLodBias;
    if (!TABLE_HAS(vk_filters, info->mag_filter) || !TABLE_HAS(vk_filters, info->min_filter))         return 0;
    if (!TABLE_HAS(vk_mipmap_modes, info->mipmap_filter))                                              return 0;
    if (!TABLE_HAS(vk_wrappings, info->x_coord_wrapping) || !TABLE_HAS(vk_wrappings, info->y_coord_wrapping)
     || !TABLE_HAS(vk_wrappings, info->z_coord_wrapping))                                              return 0;
    if (!(info->min_lod <= info->max_lod))                                                              return 0; // also rejects NaN
    if (!(info->mip_lod_bias >= -max_bias && info->mip_lod_bias <= max_bias))                          return 0;
    if (!info->unnormalized_coordinates)                                                                return 1;

    // Spec: unnormalized coordinates read mip 0 only, with one filter and clamped x / y addressing
    return info->min_filter == info->mag_filter && info->mipmap_filter == fnd_gfx_sampler_filter_nearest
        && info->min_lod == 0.0f && info->max_lod == 0.0f
        && info->x_coord_wrapping >= fnd_gfx_sampler_wrapping_repeat_clamp_coordinates
        && info->y_coord_wrapping >= fnd_gfx_sampler_wrapping_repeat_clamp_coordinates;
}

fnd_gfx_sampler* fnd_gfx_create_sampler(fnd_gfx_hardware* hardware, const fnd_gfx_sampler_create_info* info) {
    if (!sampler_info_valid(hardware, info)) return NULL;
    fnd_gfx_sampler* sampler = calloc(1, sizeof(fnd_gfx_sampler));
    if (!sampler) return NULL;
    sampler->hardware = hardware;

    if (vkCreateSampler(hardware->device, &(VkSamplerCreateInfo){
        .sType                      = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter                  = TABLE(vk_filters, info->mag_filter),
        .minFilter                  = TABLE(vk_filters, info->min_filter),
        .mipmapMode                 = TABLE(vk_mipmap_modes, info->mipmap_filter),
        .addressModeU               = TABLE(vk_wrappings, info->x_coord_wrapping),
        .addressModeV               = TABLE(vk_wrappings, info->y_coord_wrapping),
        .addressModeW               = TABLE(vk_wrappings, info->z_coord_wrapping),
        .mipLodBias                 = info->mip_lod_bias,
        .maxAnisotropy              = 1.0f,
        .compareOp                  = VK_COMPARE_OP_ALWAYS,
        .minLod                     = info->min_lod,
        .maxLod                     = info->max_lod,
        .borderColor                = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .unnormalizedCoordinates    = info->unnormalized_coordinates ? VK_TRUE : VK_FALSE,
    }, NULL, &sampler->sampler) != VK_SUCCESS) { free(sampler); return NULL; }

    return sampler;
}

void fnd_gfx_free_sampler(fnd_gfx_sampler* sampler) {
    if (!sampler) return;
    hardware_unbind(sampler->hardware, &sampler->bind_cache);
    vkDestroySampler(sampler->hardware->device, sampler->sampler, NULL);
    free(sampler);
}

uint32_t fnd_gfx_sampler_bind(fnd_gfx_sampler* sampler) {
    VkDescriptorImageInfo image_info = {.sampler = sampler->sampler};
    return hardware_bind(sampler->hardware, &sampler->bind_cache, fnd_gfx_resource_type_sampler, NULL, &image_info);
}

// ===========================
// Shader

struct fnd_gfx_shader {
    fnd_gfx_hardware*   hardware;
    VkShaderModule      module;
};

fnd_gfx_shader* fnd_gfx_create_shader(fnd_gfx_hardware* hardware, const fnd_gfx_shader_create_info* info) {
    if (!info->code || info->bytes < 4 || info->bytes % 4 || info->code[0] != 0x07230203u) return NULL; // SPIR-V magic

    fnd_gfx_shader* shader = calloc(1, sizeof(fnd_gfx_shader));
    if (!shader) return NULL;
    shader->hardware = hardware;

    if (vkCreateShaderModule(hardware->device, &(VkShaderModuleCreateInfo){
        .sType      = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize   = info->bytes,
        .pCode      = info->code,
    }, NULL, &shader->module) != VK_SUCCESS) { free(shader); return NULL; }

    return shader;
}

void fnd_gfx_free_shader(fnd_gfx_shader* shader) {
    if (!shader) return;
    vkDestroyShaderModule(shader->hardware->device, shader->module, NULL);
    free(shader);
}

// ===========================
// Graphics Pipeline

struct fnd_gfx_pipeline {
    fnd_gfx_hardware*   hardware;
    VkPipeline          pipeline;
};

static int format_has_features(const fnd_gfx_hardware* hardware, fnd_gfx_texture_format format, VkFormatFeatureFlags features) {
    VkFormatProperties properties;
    vkGetPhysicalDeviceFormatProperties(hardware->physical_device, vk_formats[format], &properties);
    return (properties.optimalTilingFeatures & features) == features;
}

// Contract and hardware checks, every enum is table checked before use
static int pipeline_info_valid(const fnd_gfx_hardware* hardware, const fnd_gfx_pipeline_create_info* info) {
    const fnd_gfx_pipeline_attachment_state* attachments = &info->attachment_state;
    const fnd_gfx_pipeline_blend_state*      blend       = &info->blend_state;
    const fnd_gfx_pipeline_rasterizer_state* rasterizer  = &info->rasterizer_state;
    fnd_gfx_texture_format                   depth       = attachments->depth_stencil_format;

    if (!info->shaders[fnd_gfx_shader_stage_vertex])                                    return 0;
    if (attachments->color_attachments_count > FND_GFX_MAX_COLOR_ATTACHMENTS)           return 0;
    if (attachments->color_attachments_count > hardware->limits.maxColorAttachments)    return 0;
    if (attachments->color_attachments_count && !attachments->color_attachments_formats) return 0;
    if (rasterizer->fill_mode == fnd_gfx_fill_mode_wireframe && !hardware->feature_wireframe) return 0;
    if (rasterizer->depth_clamp_enable && !hardware->feature_depth_clamp)               return 0;

    if (!TABLE_HAS(vk_topologies,  info->input_assembler_state.topology))               return 0;
    if (!TABLE_HAS(vk_cull_modes,  rasterizer->cull_mode))                              return 0;
    if (!TABLE_HAS(vk_fill_modes,  rasterizer->fill_mode))                              return 0;
    if (!TABLE_HAS(vk_compare_ops, info->depth_stencil_state.depth_compare_op))         return 0;
    if (!TABLE_HAS(vk_blend_ops,   blend->blend_op) || !TABLE_HAS(vk_blend_ops, blend->alpha_blend_op)) return 0;
    if (!TABLE_HAS(vk_blend_factors, blend->src_factor)       || !TABLE_HAS(vk_blend_factors, blend->dst_factor)
     || !TABLE_HAS(vk_blend_factors, blend->alpha_src_factor) || !TABLE_HAS(vk_blend_factors, blend->alpha_dst_factor)) return 0;

    // Color formats render (and blend when enabled), undefined marks an unused attachment
    VkFormatFeatureFlags color_features = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
                                        | (blend->blend_enable ? VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT : 0);
    for (uint32_t i = 0; i < attachments->color_attachments_count; i++) {
        fnd_gfx_texture_format format = attachments->color_attachments_formats[i];
        if (!TABLE_HAS(vk_formats, format))                                             return 0;
        if (!format) continue;
        if (format_aspects(format) != VK_IMAGE_ASPECT_COLOR_BIT)                        return 0;
        if (!format_has_features(hardware, format, color_features))                     return 0;
    }

    if (!TABLE_HAS(vk_formats, depth))                                                  return 0;
    if (!depth)                                                                         return 1;
    return (format_aspects(depth) & VK_IMAGE_ASPECT_DEPTH_BIT)
        && format_has_features(hardware, depth, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
}

fnd_gfx_pipeline* fnd_gfx_create_pipeline(fnd_gfx_hardware* hardware, const fnd_gfx_pipeline_create_info* info) {
    if (!pipeline_info_valid(hardware, info)) return NULL;
    const fnd_gfx_pipeline_attachment_state* attachments = &info->attachment_state;
    const fnd_gfx_pipeline_blend_state*      blend       = &info->blend_state;
    fnd_gfx_texture_format                   depth_fnd   = attachments->depth_stencil_format;

    fnd_gfx_pipeline* pipeline = calloc(1, sizeof(fnd_gfx_pipeline));
    if (!pipeline) return NULL;
    pipeline->hardware = hardware;

    // Shader stages
    uint32_t                        stages_count = 0;
    VkPipelineShaderStageCreateInfo stages[fnd_gfx_shader_stage_count];
    for (uint32_t stage = 0; stage < fnd_gfx_shader_stage_count; stage++) {
        if (!info->shaders[stage]) continue;
        stages[stages_count++] = (VkPipelineShaderStageCreateInfo){
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = vk_shader_stages[stage],
            .module = info->shaders[stage]->module,
            .pName  = "main",
        };
    }

    // Attachments
    VkFormat                            color_formats[FND_GFX_MAX_COLOR_ATTACHMENTS];
    VkPipelineColorBlendAttachmentState color_blends [FND_GFX_MAX_COLOR_ATTACHMENTS];
    for (uint32_t i = 0; i < attachments->color_attachments_count; i++) {
        color_formats[i] = TABLE(vk_formats, attachments->color_attachments_formats[i]);
        color_blends[i]  = (VkPipelineColorBlendAttachmentState){
            .blendEnable            = blend->blend_enable ? VK_TRUE : VK_FALSE,
            .colorBlendOp           = TABLE(vk_blend_ops,     blend->blend_op),
            .srcColorBlendFactor    = TABLE(vk_blend_factors, blend->src_factor),
            .dstColorBlendFactor    = TABLE(vk_blend_factors, blend->dst_factor),
            .alphaBlendOp           = TABLE(vk_blend_ops,     blend->alpha_blend_op),
            .srcAlphaBlendFactor    = TABLE(vk_blend_factors, blend->alpha_src_factor),
            .dstAlphaBlendFactor    = TABLE(vk_blend_factors, blend->alpha_dst_factor),
            .colorWriteMask         = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
    }

    VkFormat depth_format   = vk_formats[depth_fnd];
    VkFormat stencil_format = format_aspects(depth_fnd) & VK_IMAGE_ASPECT_STENCIL_BIT ? depth_format : VK_FORMAT_UNDEFINED;

    if (vkCreateGraphicsPipelines(hardware->device, VK_NULL_HANDLE, 1, &(VkGraphicsPipelineCreateInfo){
        .sType                  = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext                  = &(VkPipelineRenderingCreateInfo){
            .sType                      = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount       = attachments->color_attachments_count,
            .pColorAttachmentFormats    = color_formats,
            .depthAttachmentFormat      = depth_format,
            .stencilAttachmentFormat    = stencil_format,
        },
        .stageCount             = stages_count,
        .pStages                = stages,
        .pVertexInputState      = &(VkPipelineVertexInputStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
        },
        .pInputAssemblyState    = &(VkPipelineInputAssemblyStateCreateInfo){
            .sType      = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology   = TABLE(vk_topologies, info->input_assembler_state.topology),
        },
        .pViewportState         = &(VkPipelineViewportStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1
        },
        .pRasterizationState    = &(VkPipelineRasterizationStateCreateInfo){
            .sType              = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .depthClampEnable   = info->rasterizer_state.depth_clamp_enable ? VK_TRUE : VK_FALSE,
            .polygonMode        = TABLE(vk_fill_modes, info->rasterizer_state.fill_mode),
            .cullMode           = TABLE(vk_cull_modes, info->rasterizer_state.cull_mode),
            .frontFace          = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth          = 1.0f,
        },
        .pMultisampleState      = &(VkPipelineMultisampleStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
        },
        .pDepthStencilState     = &(VkPipelineDepthStencilStateCreateInfo){
            .sType              = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable    = info->depth_stencil_state.depth_test_enable  ? VK_TRUE : VK_FALSE,
            .depthWriteEnable   = info->depth_stencil_state.depth_write_enable ? VK_TRUE : VK_FALSE,
            .depthCompareOp     = TABLE(vk_compare_ops, info->depth_stencil_state.depth_compare_op),
        },
        .pColorBlendState       = &(VkPipelineColorBlendStateCreateInfo){
            .sType              = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount    = attachments->color_attachments_count,
            .pAttachments       = color_blends,
        },
        .pDynamicState          = &(VkPipelineDynamicStateCreateInfo){
            .sType              = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount  = 2,
            .pDynamicStates     = (VkDynamicState[]){VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR},
        },
        .layout                 = hardware->pipeline_layout,
        .basePipelineIndex      = -1,
    }, NULL, &pipeline->pipeline) != VK_SUCCESS) { free(pipeline); return NULL; }

    return pipeline;
}

void fnd_gfx_free_pipeline(fnd_gfx_pipeline* pipeline) {
    if (!pipeline) return;
    vkDestroyPipeline(pipeline->hardware->device, pipeline->pipeline, NULL);
    free(pipeline);
}

// ===========================
// General Commands

typedef struct use_scope {
    VkPipelineStageFlags2   stages;
    VkAccessFlags2          access;
    VkImageLayout           layout;
} use_scope;

// Uses not executed by the domain get no stages, timelines order them
static use_scope use_to_vk(fnd_gfx_use use, fnd_gfx_command_domain domain) {
    const int graphics = domain == fnd_gfx_command_domain_graphics;
    const VkPipelineStageFlags2 shaders = graphics ? VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : 0;

    use_scope s = {VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE, VK_IMAGE_LAYOUT_UNDEFINED};
    switch (use) {
    case fnd_gfx_use_none:
        break;
    case fnd_gfx_use_copy_source:
        s = (use_scope){VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL}; break;
    case fnd_gfx_use_copy_target:
        s = (use_scope){VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL}; break;
    case fnd_gfx_use_shader_read:
        s = (use_scope){shaders, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL}; break;
    case fnd_gfx_use_shader_read_write:
        s = (use_scope){shaders, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL}; break;
    case fnd_gfx_use_color_attachment:
        s = (use_scope){
            graphics ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : 0,
            VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL
        }; break;
    case fnd_gfx_use_depth_stencil_attachment:
        s = (use_scope){
            graphics ? VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT : 0,
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL
        }; break;
    case fnd_gfx_use_present:
        s.layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; break;
    default: assert(0 && "Invalid fnd_gfx_use!");
    }

    if (!s.stages) s.access = VK_ACCESS_2_NONE;
    return s;
}

// A side without stages borrows the other side's stages, so the barrier and its layout transition
// chain to timeline waits and signals (ALL_COMMANDS); an empty scope would leave the transition unordered
static void use_scopes(fnd_gfx_command_domain domain, fnd_gfx_use before, fnd_gfx_use after, use_scope* src, use_scope* dst) {
    *src = use_to_vk(before, domain);
    *dst = use_to_vk(after,  domain);
    if (!src->stages && !dst->stages) src->stages = dst->stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    else if (!src->stages)            src->stages = dst->stages;
    else if (!dst->stages)            dst->stages = src->stages;
}

void fnd_gfx_cmd_use_buffer(fnd_gfx_commands* commands, fnd_gfx_buffer* buffer, fnd_gfx_use before, fnd_gfx_use after) {
    assert(after != fnd_gfx_use_none && before != fnd_gfx_use_present && after != fnd_gfx_use_present);
    use_scope src, dst; use_scopes(commands->domain, before, after, &src, &dst);

    vkCmdPipelineBarrier2(commands->buffer, &(VkDependencyInfo){
        .sType                      = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .bufferMemoryBarrierCount   = 1,
        .pBufferMemoryBarriers      = &(VkBufferMemoryBarrier2){
            .sType                  = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
            .srcStageMask           = src.stages,
            .srcAccessMask          = src.access,
            .dstStageMask           = dst.stages,
            .dstAccessMask          = dst.access,
            .srcQueueFamilyIndex    = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex    = VK_QUEUE_FAMILY_IGNORED,
            .buffer                 = buffer->buffer,
            .offset                 = 0,
            .size                   = VK_WHOLE_SIZE,
        },
    });
}

void fnd_gfx_cmd_use_texture(fnd_gfx_commands* commands, fnd_gfx_texture* texture, fnd_gfx_use before, fnd_gfx_use after) {
    assert(after != fnd_gfx_use_none);
    assert((before != fnd_gfx_use_present && after != fnd_gfx_use_present) || texture->external);
    use_scope src, dst; use_scopes(commands->domain, before, after, &src, &dst);

    vkCmdPipelineBarrier2(commands->buffer, &(VkDependencyInfo){
        .sType                      = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount    = 1,
        .pImageMemoryBarriers       = &(VkImageMemoryBarrier2){
            .sType                  = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask           = src.stages,
            .srcAccessMask          = src.access,
            .dstStageMask           = dst.stages,
            .dstAccessMask          = dst.access,
            .oldLayout              = src.layout,
            .newLayout              = dst.layout,
            .srcQueueFamilyIndex    = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex    = VK_QUEUE_FAMILY_IGNORED,
            .image                  = texture->image,
            .subresourceRange       = {format_aspects(texture->format), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS},
        },
    });
}

void fnd_gfx_cmd_write_constants(fnd_gfx_commands* commands, uint32_t offset, uint32_t bytes, const void* data) {
    assert(commands->domain != fnd_gfx_command_domain_transfer);
    assert(offset % 4 == 0 && bytes % 4 == 0 && bytes && offset + bytes <= FND_GFX_MAX_CONSTANTS_BYTES);
    vkCmdPushConstants(commands->buffer, commands->hardware->pipeline_layout, VK_SHADER_STAGE_ALL, offset, bytes, data);
}

// ===========================
// Transfer Commands

// Staging needs no use declarations, writes into it are ordered against
// earlier copies on the queue and made visible to the host and later copies
static void staging_write_barrier(fnd_gfx_commands* commands, int after_write) {
    vkCmdPipelineBarrier2(commands->buffer, &(VkDependencyInfo){
        .sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1,
        .pMemoryBarriers    = &(VkMemoryBarrier2){
            .sType          = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
            .srcStageMask   = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
            .srcAccessMask  = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .dstStageMask   = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | (after_write ? VK_PIPELINE_STAGE_2_HOST_BIT : 0),
            .dstAccessMask  = after_write ? VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_HOST_READ_BIT : VK_ACCESS_2_TRANSFER_WRITE_BIT,
        },
    });
}

#ifndef NDEBUG
// Spec: region inside the mip, offsets and sizes in queue granularity (zero: whole mip) unless reaching the mip edge,
// staging range inside staging, staging offset aligned to texel (4 for depth)
static int texture_copy_valid(
    const fnd_gfx_commands* commands, const fnd_gfx_texture* texture, const fnd_gfx_staging* staging,
    uint64_t staging_offset, fnd_gfx_texture_region region
) {
    if (region.mip_level >= texture->mip_levels || region.array_layer >= texture->layers) return 0;

    VkExtent3D g          = commands->hardware->copy_granularity[commands->domain];
    uint32_t   offset [3] = {region.offset.width, region.offset.height, region.offset.depth};
    uint32_t   size   [3] = {region.size.width,   region.size.height,   region.size.depth};
    uint32_t   grain  [3] = {g.width, g.height, g.depth};
    uint32_t   extent [3] = {
        max_u32(texture->dimensions.width  >> region.mip_level, 1),
        max_u32(texture->dimensions.height >> region.mip_level, 1),
        max_u32(texture->dimensions.depth  >> region.mip_level, 1),
    };

    for (int i = 0; i < 3; i++) {
        if (!size[i] || offset[i] > extent[i] || size[i] > extent[i] - offset[i]) return 0;
        int edge = offset[i] + size[i] == extent[i];
        if (!grain[i] && (offset[i] || !edge))                                      return 0;
        if (grain[i] && (offset[i] % grain[i] || (size[i] % grain[i] && !edge)))     return 0;
    }

    uint64_t texel = fnd_gfx_texture_format_get_pixel_bytes(texture->format);
    uint64_t align = format_aspects(texture->format) & VK_IMAGE_ASPECT_DEPTH_BIT ? 4 : texel;
    uint64_t bytes = (uint64_t)size[0] * size[1] * size[2] * texel;   // cannot overflow, sizes are within hardware image extents
    return staging_offset % align == 0 && staging_offset <= staging->bytes && bytes <= staging->bytes - staging_offset;
}
#endif

static VkBufferImageCopy texture_region_to_vk(const fnd_gfx_texture* texture, uint64_t buffer_offset, fnd_gfx_texture_region region) {
    return (VkBufferImageCopy){
        .bufferOffset       = buffer_offset,
        .imageSubresource   = {format_aspects(texture->format) & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                               region.mip_level, region.array_layer, 1},
        .imageOffset        = {(int32_t)region.offset.width, (int32_t)region.offset.height, (int32_t)region.offset.depth},
        .imageExtent        = {region.size.width, region.size.height, region.size.depth},
    };
}

void fnd_gfx_tcmd_copy_staging_to_buffer(
    fnd_gfx_commands* commands, fnd_gfx_staging* source, fnd_gfx_buffer* target,
    uint64_t source_offset, uint64_t target_offset, uint64_t bytes
) {
    assert(target->usage & fnd_gfx_buffer_usage_copy_target);
    assert(bytes && source_offset + bytes <= source->bytes && target_offset + bytes <= target->bytes);
    vkCmdCopyBuffer(commands->buffer, source->buffer, target->buffer, 1, &(VkBufferCopy){source_offset, target_offset, bytes});
}

void fnd_gfx_tcmd_copy_buffer_to_staging(
    fnd_gfx_commands* commands, fnd_gfx_buffer* source, fnd_gfx_staging* target,
    uint64_t source_offset, uint64_t target_offset, uint64_t bytes
) {
    assert(source->usage & fnd_gfx_buffer_usage_copy_source);
    assert(bytes && source_offset + bytes <= source->bytes && target_offset + bytes <= target->bytes);
    staging_write_barrier(commands, 0);
    vkCmdCopyBuffer(commands->buffer, source->buffer, target->buffer, 1, &(VkBufferCopy){source_offset, target_offset, bytes});
    staging_write_barrier(commands, 1);
}

void fnd_gfx_tcmd_copy_buffer_to_buffer(
    fnd_gfx_commands* commands, fnd_gfx_buffer* source, fnd_gfx_buffer* target,
    uint64_t source_offset, uint64_t target_offset, uint64_t bytes
) {
    assert((source->usage & fnd_gfx_buffer_usage_copy_source) && (target->usage & fnd_gfx_buffer_usage_copy_target));
    assert(bytes && source_offset + bytes <= source->bytes && target_offset + bytes <= target->bytes);
    vkCmdCopyBuffer(commands->buffer, source->buffer, target->buffer, 1, &(VkBufferCopy){source_offset, target_offset, bytes});
}

void fnd_gfx_tcmd_copy_staging_to_texture(
    fnd_gfx_commands* commands, fnd_gfx_staging* source, fnd_gfx_texture* target,
    uint64_t source_offset, fnd_gfx_texture_region target_region
) {
    assert(target->usage & fnd_gfx_texture_usage_copy_target);
    assert(texture_copy_valid(commands, target, source, source_offset, target_region));
    VkBufferImageCopy region = texture_region_to_vk(target, source_offset, target_region);
    vkCmdCopyBufferToImage(commands->buffer, source->buffer, target->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
}

void fnd_gfx_tcmd_copy_texture_to_staging(
    fnd_gfx_commands* commands, fnd_gfx_texture* source, fnd_gfx_staging* target,
    fnd_gfx_texture_region source_region, uint64_t target_offset
) {
    assert(source->usage & fnd_gfx_texture_usage_copy_source);
    assert(texture_copy_valid(commands, source, target, target_offset, source_region));
    VkBufferImageCopy region = texture_region_to_vk(source, target_offset, source_region);
    staging_write_barrier(commands, 0);
    vkCmdCopyImageToBuffer(commands->buffer, source->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target->buffer, 1, &region);
    staging_write_barrier(commands, 1);
}

// ===========================
// Graphics Commands

static VkRenderingAttachmentInfo rendering_attachment_to_vk(const fnd_gfx_gcmd_rendering_attachment_info* info, int depth) {
    VkRenderingAttachmentInfo attachment = {
        .sType          = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView      = info->texture->attachment_view,
        .imageLayout    = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
        .loadOp         = TABLE(vk_load_ops,  info->load_op),
        .storeOp        = TABLE(vk_store_ops, info->store_op),
    };
    if (depth) attachment.clearValue.depthStencil = (VkClearDepthStencilValue){info->clear_depth, info->clear_stencil};
    else       attachment.clearValue.color = (VkClearColorValue){{info->clear_color.r, info->clear_color.g, info->clear_color.b, info->clear_color.a}};
    return attachment;
}

void fnd_gfx_gcmd_begin_rendering(fnd_gfx_commands* commands, const fnd_gfx_gcmd_rendering_info* info) {
    assert(commands->domain == fnd_gfx_command_domain_graphics);
    assert(info->color_attachments_count <= FND_GFX_MAX_COLOR_ATTACHMENTS);

    VkRenderingAttachmentInfo colors[FND_GFX_MAX_COLOR_ATTACHMENTS];
    for (uint32_t i = 0; i < info->color_attachments_count; i++) {
        assert(info->color_attachments[i].texture->attachment_view && "Texture is not an attachment!");
        colors[i] = rendering_attachment_to_vk(&info->color_attachments[i], 0);
    }

    VkRenderingAttachmentInfo depth   = {0};
    VkImageAspectFlags        aspects = 0;
    if (info->depth_stencil_attachment) {
        assert(info->depth_stencil_attachment->texture->attachment_view && "Texture is not an attachment!");
        depth   = rendering_attachment_to_vk(info->depth_stencil_attachment, 1);
        aspects = format_aspects(info->depth_stencil_attachment->texture->format);
    }

    vkCmdBeginRendering(commands->buffer, &(VkRenderingInfo){
        .sType                  = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea             = {{(int32_t)info->area_offset_x, (int32_t)info->area_offset_y}, {info->area_width, info->area_height}},
        .layerCount             = 1,
        .colorAttachmentCount   = info->color_attachments_count,
        .pColorAttachments      = colors,
        .pDepthAttachment       = aspects & VK_IMAGE_ASPECT_DEPTH_BIT   ? &depth : NULL,
        .pStencilAttachment     = aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? &depth : NULL,
    });
}

void fnd_gfx_gcmd_finish_rendering(fnd_gfx_commands* commands) {
    assert(commands->domain == fnd_gfx_command_domain_graphics);
    vkCmdEndRendering(commands->buffer);
}

void fnd_gfx_gcmd_bind_graphics_pipeline(fnd_gfx_commands* commands, fnd_gfx_pipeline* pipeline) {
    assert(commands->domain == fnd_gfx_command_domain_graphics && pipeline->hardware == commands->hardware);
    vkCmdBindPipeline(commands->buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline);
}

void fnd_gfx_gcmd_draw(
    fnd_gfx_commands* commands,
    uint32_t vertices_base, uint32_t vertices_count,
    uint32_t instances_base, uint32_t instances_count
) {
    assert(commands->domain == fnd_gfx_command_domain_graphics);
    vkCmdDraw(commands->buffer, vertices_count, instances_count, vertices_base, instances_base);
}

void fnd_gfx_gcmd_set_scissors(fnd_gfx_commands* commands, uint32_t root_x, uint32_t root_y, uint32_t width, uint32_t height) {
    assert(commands->domain == fnd_gfx_command_domain_graphics);
    vkCmdSetScissor(commands->buffer, 0, 1, &(VkRect2D){{(int32_t)root_x, (int32_t)root_y}, {width, height}});
}

void fnd_gfx_gcmd_set_viewport(fnd_gfx_commands* commands, int32_t root_x, int32_t root_y, uint32_t width, uint32_t height) {
    assert(commands->domain == fnd_gfx_command_domain_graphics);
    vkCmdSetViewport(commands->buffer, 0, 1, &(VkViewport){(float)root_x, (float)root_y, (float)width, (float)height, 0.0f, 1.0f});
}

// ===========================
// Window

struct fnd_gfx_window {
    fnd_gfx_hardware*   hardware;
    GLFWwindow*         window;
    VkSurfaceKHR        surface;
    VkSurfaceFormatKHR  surface_format;     // picked once, stable across rebuilds
    VkPresentModeKHR    present_mode;
    uint32_t            desired_images;
    int                 needs_rebuild;      // resized or out of date
    float               scroll;             // accumulated since last acquire

    // Swapchain, rebuilt on resize
    VkSwapchainKHR      swapchain;
    uint32_t            width, height;
    uint32_t            image_count;
    fnd_gfx_texture     images            [WINDOW_MAX_IMAGES];
    VkSemaphore         present_semaphores[WINDOW_MAX_IMAGES];  // per image, reusable once image is acquired again

    // Acquire semaphores, slot is reusable once acquire_timeline passed its value
    VkSemaphore         acquire_timeline;
    uint64_t            acquire_count;
    VkSemaphore         acquire_semaphores[WINDOW_ACQUIRE_SLOTS];
    uint64_t            acquire_values    [WINDOW_ACQUIRE_SLOTS];
};

static void window_scroll_callback(GLFWwindow* platform_window, double xoffset, double yoffset) {
    (void)xoffset;
    fnd_gfx_window* window = glfwGetWindowUserPointer(platform_window);
    window->scroll += (float)yoffset;
}

static void window_framebuffer_callback(GLFWwindow* platform_window, int width, int height) {
    (void)width; (void)height;
    fnd_gfx_window* window = glfwGetWindowUserPointer(platform_window);
    window->needs_rebuild = 1;
}

// Requires idle hardware
static void window_release_images(fnd_gfx_window* window) {
    VkDevice device = window->hardware->device;
    for (uint32_t i = 0; i < window->image_count; i++) {
        vkDestroyImageView(device, window->images[i].attachment_view, NULL);
        vkDestroySemaphore(device, window->present_semaphores[i], NULL);
    }
    window->image_count = 0;
    window->width = window->height = 0;
}

// Returns 1 when ready, 0 when nothing can be presented (zero size), -1 on failure
static int window_rebuild(fnd_gfx_window* window) {
    fnd_gfx_hardware* hardware = window->hardware;
    VkDevice          device   = hardware->device;

    // Rebuilds are rare, idle hardware makes retiring the old swapchain trivially safe
    if (!fnd_gfx_hardware_wait_idle(hardware)) return -1;
    window_release_images(window);

    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(hardware->physical_device, window->surface, &caps) != VK_SUCCESS) return -1;

    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        int fw, fh; glfwGetFramebufferSize(window->window, &fw, &fh);
        extent.width  = max_u32(caps.minImageExtent.width,  min_u32((uint32_t)fw, caps.maxImageExtent.width));
        extent.height = max_u32(caps.minImageExtent.height, min_u32((uint32_t)fh, caps.maxImageExtent.height));
    }

    VkSwapchainKHR old = window->swapchain;
    window->swapchain  = VK_NULL_HANDLE;

    if (extent.width == 0 || extent.height == 0) {
        vkDestroySwapchainKHR(device, old, NULL);
        return 0;   // minimized, retried on next acquire
    }

    uint32_t images = max_u32(window->desired_images, caps.minImageCount);
    if (caps.maxImageCount) images = min_u32(images, caps.maxImageCount);
    images = min_u32(images, WINDOW_MAX_IMAGES);

    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    while (!(caps.supportedCompositeAlpha & alpha) && alpha < VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) alpha <<= 1;

    uint32_t families[2] = {hardware->domain_family[fnd_gfx_command_domain_graphics], hardware->present_family};
    int      concurrent  = families[0] != families[1];

    VkResult result = vkCreateSwapchainKHR(device, &(VkSwapchainCreateInfoKHR){
        .sType                  = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface                = window->surface,
        .minImageCount          = images,
        .imageFormat            = window->surface_format.format,
        .imageColorSpace        = window->surface_format.colorSpace,
        .imageExtent            = extent,
        .imageArrayLayers       = 1,
        .imageUsage             = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode       = concurrent ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount  = concurrent ? 2 : 0,
        .pQueueFamilyIndices    = families,
        .preTransform           = caps.currentTransform,
        .compositeAlpha         = alpha,
        .presentMode            = window->present_mode,
        .clipped                = VK_TRUE,
        .oldSwapchain           = old,
    }, NULL, &window->swapchain);
    vkDestroySwapchainKHR(device, old, NULL);
    if (result != VK_SUCCESS) { window->swapchain = VK_NULL_HANDLE; return -1; }

    VkImage  swapchain_images[WINDOW_MAX_IMAGES];
    uint32_t count = WINDOW_MAX_IMAGES;
    if (vkGetSwapchainImagesKHR(device, window->swapchain, &count, swapchain_images) != VK_SUCCESS) goto _fail;

    for (uint32_t i = 0; i < count; i++) {
        VkImageView view = create_view(device, swapchain_images[i], VK_IMAGE_VIEW_TYPE_2D, window->surface_format.format,
            (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
        if (!view) goto _fail;

        window->images[i] = (fnd_gfx_texture){
            .hardware           = hardware,
            .image              = swapchain_images[i],
            .attachment_view    = view,
            .dimensions         = {extent.width, extent.height, 1},
            .format             = fnd_format_from_vk(window->surface_format.format),
            .usage              = fnd_gfx_texture_usage_color_attachment,
            .mip_levels         = 1,
            .layers             = 1,
            .external           = 1,
        };
        window->image_count = i + 1;

        if (vkCreateSemaphore(device, &(VkSemaphoreCreateInfo){.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}, NULL, &window->present_semaphores[i]) != VK_SUCCESS) {
            vkDestroyImageView(device, view, NULL); window->image_count = i;
            goto _fail;
        }
    }

    window->width         = extent.width;
    window->height        = extent.height;
    window->needs_rebuild = 0;
    return 1;

_fail:
    window_release_images(window);
    vkDestroySwapchainKHR(device, window->swapchain, NULL);
    window->swapchain = VK_NULL_HANDLE;
    return -1;
}

static int window_pick_surface(fnd_gfx_window* window) {
    VkPhysicalDevice device = window->hardware->physical_device;

    // Format: sRGB color space only (others are HDR / wide gamut), prefer bgra8 srgb, else first expressible format
    VkSurfaceFormatKHR formats[64]; uint32_t formats_count = 64;
    VkResult result = vkGetPhysicalDeviceSurfaceFormatsKHR(device, window->surface, &formats_count, formats);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) return 0;

    int found = 0;
    for (uint32_t i = 0; i < formats_count; i++) {
        if (formats[i].colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR || !fnd_format_from_vk(formats[i].format)) continue;
        int preferred = formats[i].format == VK_FORMAT_B8G8R8A8_SRGB;
        if (!found || preferred) window->surface_format = formats[i];
        found = 1;
        if (preferred) break;
    }
    if (!found) return 0;

    // Presentation: prefer mailbox, fifo is guaranteed
    VkPresentModeKHR modes[16]; uint32_t modes_count = 16;
    result = vkGetPhysicalDeviceSurfacePresentModesKHR(device, window->surface, &modes_count, modes);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) return 0;

    window->present_mode = VK_PRESENT_MODE_FIFO_KHR;
    for (uint32_t i = 0; i < modes_count; i++) if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) window->present_mode = modes[i];
    return 1;
}

fnd_gfx_window* fnd_gfx_create_window(fnd_gfx_hardware* hardware, const fnd_gfx_window_create_info* info) {
    if (!hardware->present_queue || hardware->domain_family[fnd_gfx_command_domain_graphics] == UINT32_MAX) return NULL;

    fnd_gfx_window* window = calloc(1, sizeof(fnd_gfx_window));
    if (!window) return NULL;
    window->hardware       = hardware;
    window->desired_images = info->image_count;
    window->needs_rebuild  = 1;

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE,    GLFW_TRUE);
    window->window = glfwCreateWindow((int)info->width, (int)info->height, info->title, NULL, NULL);
    if (!window->window) goto _fail;

    glfwSetWindowUserPointer        (window->window, window);
    glfwSetScrollCallback           (window->window, window_scroll_callback);
    glfwSetFramebufferSizeCallback  (window->window, window_framebuffer_callback);

    if (glfwCreateWindowSurface(hardware->library->instance, window->window, NULL, &window->surface) != VK_SUCCESS) goto _fail;

    VkBool32 supported = VK_FALSE;
    if (vkGetPhysicalDeviceSurfaceSupportKHR(hardware->physical_device, hardware->present_family, window->surface, &supported) != VK_SUCCESS || !supported) goto _fail;
    if (!window_pick_surface(window)) goto _fail;

    // Acquire synchronization
    if (vkCreateSemaphore(hardware->device, &(VkSemaphoreCreateInfo){
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &(VkSemaphoreTypeCreateInfo){.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE},
    }, NULL, &window->acquire_timeline) != VK_SUCCESS) goto _fail;

    for (uint32_t i = 0; i < WINDOW_ACQUIRE_SLOTS; i++) {
        if (vkCreateSemaphore(hardware->device, &(VkSemaphoreCreateInfo){
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO
        }, NULL, &window->acquire_semaphores[i]) != VK_SUCCESS) goto _fail;
    }

    if (window_rebuild(window) < 0) goto _fail;
    return window;

_fail: fnd_gfx_free_window(window); return NULL;
}

void fnd_gfx_free_window(fnd_gfx_window* window) {
    if (!window) return;
    fnd_gfx_hardware* hardware = window->hardware;

    fnd_gfx_hardware_wait_idle(hardware);
    window_release_images(window);
    vkDestroySwapchainKHR(hardware->device, window->swapchain, NULL);
    for (uint32_t i = 0; i < WINDOW_ACQUIRE_SLOTS; i++) vkDestroySemaphore(hardware->device, window->acquire_semaphores[i], NULL);
    vkDestroySemaphore(hardware->device, window->acquire_timeline, NULL);
    vkDestroySurfaceKHR(hardware->library->instance, window->surface, NULL);
    if (window->window) glfwDestroyWindow(window->window);
    free(window);
}

int fnd_gfx_window_acquire(fnd_gfx_window* window, fnd_gfx_timeline* signal_timeline, uint64_t signal_value, uint32_t* out_index) {
    assert(signal_timeline && out_index);
    fnd_gfx_hardware* hardware = window->hardware;

    window->scroll = 0.0f;
    glfwPollEvents();

    if (window->needs_rebuild) {
        // Minimized, nothing to present; skip the rebuild and its idle wait until restored
        int fw, fh; glfwGetFramebufferSize(window->window, &fw, &fh);
        if (fw <= 0 || fh <= 0) { window->width = window->height = 0; return 0; }
        if (window_rebuild(window) != 1) return 0;
    }

    // Slot semaphore is free once the submit that waited it executed
    uint32_t slot = (uint32_t)(window->acquire_count % WINDOW_ACQUIRE_SLOTS);
    if (vkWaitSemaphores(hardware->device, &(VkSemaphoreWaitInfo){
        .sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .semaphoreCount = 1,
        .pSemaphores    = &window->acquire_timeline,
        .pValues        = &window->acquire_values[slot],
    }, UINT64_MAX) != VK_SUCCESS) return 0;

    uint32_t index;
    VkResult result = vkAcquireNextImageKHR(hardware->device, window->swapchain, UINT64_MAX, window->acquire_semaphores[slot], VK_NULL_HANDLE, &index);
    if      (result == VK_SUBOPTIMAL_KHR)        window->needs_rebuild = 1;     // image acquired, rebuild next frame
    else if (result == VK_ERROR_OUT_OF_DATE_KHR) { window->needs_rebuild = 1; return 0; }
    else if (result != VK_SUCCESS)               return 0;

    // Translate binary acquire semaphore into timelines
    uint64_t acquire_value = window->acquire_count + 1;
    VkSemaphoreSubmitInfo signals[2] = {
        {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = signal_timeline->semaphore, .value = signal_value,  .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},
        {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = window->acquire_timeline,   .value = acquire_value, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},
    };

    if (!queue_submit(hardware->present_queue, &(VkSubmitInfo2){
        .sType                      = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount     = 1,
        .pWaitSemaphoreInfos        = &(VkSemaphoreSubmitInfo){
            .sType      = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore  = window->acquire_semaphores[slot],
            .stageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        },
        .signalSemaphoreInfoCount   = 2,
        .pSignalSemaphoreInfos      = signals,
    })) return 0;

    window->acquire_count         = acquire_value;
    window->acquire_values[slot]  = acquire_value;
    *out_index = index;
    return 1;
}

int fnd_gfx_window_present(fnd_gfx_window* window, const fnd_gfx_present_info* info) {
    if (!window->swapchain || info->image_index >= window->image_count || info->wait_count > FND_GFX_MAX_SUBMIT_ITEMS) return 0;
    hardware_queue* queue = window->hardware->present_queue;

    VkSemaphoreSubmitInfo waits[FND_GFX_MAX_SUBMIT_ITEMS];
    timeline_submit_infos(waits, info->wait_count, info->wait_timelines, info->wait_values);

    // Timelines cannot be waited by presentation, translate into binary semaphore
    fnd_thr_mutex_lock(queue->mutex);
    VkResult result = vkQueueSubmit2(queue->queue, 1, &(VkSubmitInfo2){
        .sType                      = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount     = info->wait_count,
        .pWaitSemaphoreInfos        = waits,
        .signalSemaphoreInfoCount   = 1,
        .pSignalSemaphoreInfos      = &(VkSemaphoreSubmitInfo){
            .sType      = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore  = window->present_semaphores[info->image_index],
            .stageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        },
    }, VK_NULL_HANDLE);

    if (result == VK_SUCCESS) result = vkQueuePresentKHR(queue->queue, &(VkPresentInfoKHR){
        .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores    = &window->present_semaphores[info->image_index],
        .swapchainCount     = 1,
        .pSwapchains        = &window->swapchain,
        .pImageIndices      = &info->image_index,
    });
    fnd_thr_mutex_unlock(queue->mutex);

    if (result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR) {
        window->needs_rebuild = 1;
        return 1;
    }
    return result == VK_SUCCESS;
}

int fnd_gfx_window_query_shall_close(fnd_gfx_window* window) {
    return glfwWindowShouldClose(window->window);
}

int fnd_gfx_window_query_is_focused(fnd_gfx_window* window) {
    return glfwGetWindowAttrib(window->window, GLFW_FOCUSED);
}

void fnd_gfx_window_query_cursor_pos(fnd_gfx_window* window, int* xpos, int* ypos) {
    double x, y; glfwGetCursorPos(window->window, &x, &y);
    if (xpos) *xpos = (int)x;
    if (ypos) *ypos = (int)y;
}

void fnd_gfx_window_query_input(fnd_gfx_window* window, int* left_pressed, int* right_pressed, float* scroll) {
    if (left_pressed)  *left_pressed  = glfwGetMouseButton(window->window, GLFW_MOUSE_BUTTON_LEFT)  == GLFW_PRESS;
    if (right_pressed) *right_pressed = glfwGetMouseButton(window->window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
    if (scroll)        *scroll        = window->scroll;
}

void fnd_gfx_window_query_size(fnd_gfx_window* window, uint32_t* width, uint32_t* height) {
    if (width)  *width  = window->width;
    if (height) *height = window->height;
}

fnd_gfx_texture* fnd_gfx_window_query_image(fnd_gfx_window* window, uint32_t image_index) {
    assert(image_index < window->image_count);
    return &window->images[image_index];
}

fnd_gfx_texture_format fnd_gfx_window_query_format(fnd_gfx_window* window) {
    return fnd_format_from_vk(window->surface_format.format);
}

#else
    #error "No fundatio graphics.h backend set!"
#endif
#endif