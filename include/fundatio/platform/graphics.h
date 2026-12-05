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
- Support is checked at hardware creation, unsupported hardware yields fnd_gfx_status_err_unsupported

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
- Fallible functions return fnd_gfx_status, out-params are cleared first so failure leaves them NULL / 0
- Create functions take the created object as first argument
- Object handles are trusted, parameters are checked in every build
- Recording commands return status too; the first failure is kept, later commands are skipped
    and fnd_gfx_create_commands returns that failure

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

#if !defined(__STDC_VERSION__) || __STDC_VERSION__ < 201112L
    #error "fundatio: C11 or newer C compiler required"
#endif

// ===========================
// Dependency

#include <stdint.h>

// ===========================
// Limits

#define FND_GFX_INVALID_INDEX           UINT32_MAX
#define FND_GFX_MAX_SUBMIT_ITEMS        16      // Max lists, waits and signals per submit / present
#define FND_GFX_MAX_COLOR_ATTACHMENTS   8       // Also limited by hardware (at least 4)
#define FND_GFX_MAX_CONSTANTS_BYTES     128     // Constants range shared by all shader stages

// ===========================
// Status

typedef enum fnd_gfx_status {
    fnd_gfx_status_ok = 0,

    // Caller
    fnd_gfx_status_err_invalid_argument,        // parameter breaks the documented contract
    fnd_gfx_status_err_invalid_state,           // call not allowed now (second library, draw outside rendering...)

    // Hardware
    fnd_gfx_status_err_unsupported,             // hardware, format or driver lacks the requested feature
    fnd_gfx_status_err_limit_reached,           // fixed capacity exhausted (shader indices)

    // Memory
    fnd_gfx_status_err_out_of_host_memory,
    fnd_gfx_status_err_out_of_device_memory,

    // Runtime
    fnd_gfx_status_err_not_ready,               // window has no image this frame (minimized, rebuilt), retry later
    fnd_gfx_status_err_device_lost,             // hardware stopped working, free and recreate it
    fnd_gfx_status_err_platform,                // windowing system or Vulkan loader failure
    fnd_gfx_status_err_driver,                  // any other driver failure
} fnd_gfx_status;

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
fnd_gfx_status fnd_gfx_create_library(fnd_gfx_library** library, const fnd_gfx_library_create_info* info);
void fnd_gfx_free_library(fnd_gfx_library*);

// detected devices count
uint32_t       fnd_gfx_library_query_hardware_count(fnd_gfx_library*);

// name owned by library
fnd_gfx_status fnd_gfx_library_query_hardware_name(fnd_gfx_library*, uint32_t index, const char** out_name);

// ok when hardware meets the requirements of this library, err_unsupported otherwise
fnd_gfx_status fnd_gfx_library_query_hardware_support(fnd_gfx_library*, uint32_t index);

// ok when hardware can present to windows, err_unsupported otherwise
fnd_gfx_status fnd_gfx_library_query_hardware_windowing_support(fnd_gfx_library*, uint32_t index);

// how many work groups of domain truly work simultaneously, 0 when domain is unavailable
fnd_gfx_status fnd_gfx_library_query_hardware_concurrent_work_groups(fnd_gfx_library*, uint32_t index, fnd_gfx_command_domain domain, uint8_t* out_count);

// ===========================
// Hardware

typedef struct fnd_gfx_hardware_create_info {
    uint32_t    hardware_index;                                         // library detected hardware index
    int         enable_windowing;                                       // enable windowing on this hardware
    uint8_t     work_groups_per_domain[fnd_gfx_command_domain_count];   // 0 disables the domain
    uint32_t    shader_resources_limit[fnd_gfx_resource_type_count];    // maximum objects of type accessed by shaders
} fnd_gfx_hardware_create_info;

typedef struct fnd_gfx_hardware fnd_gfx_hardware;
fnd_gfx_status fnd_gfx_create_hardware(fnd_gfx_hardware** hardware, fnd_gfx_library*, const fnd_gfx_hardware_create_info* info);
void fnd_gfx_free_hardware(fnd_gfx_hardware*);

// Wait till hardware has no work at all
fnd_gfx_status fnd_gfx_hardware_wait_idle(fnd_gfx_hardware*);

// ===========================
// Timeline

typedef struct fnd_gfx_timeline_create_info {
    uint64_t initial_value;
} fnd_gfx_timeline_create_info;

typedef struct fnd_gfx_timeline fnd_gfx_timeline;
fnd_gfx_status fnd_gfx_create_timeline(fnd_gfx_timeline** timeline, fnd_gfx_hardware*, const fnd_gfx_timeline_create_info* info);
void fnd_gfx_free_timeline(fnd_gfx_timeline*);

fnd_gfx_status fnd_gfx_timeline_signal     (fnd_gfx_timeline*, uint64_t value);       // set value from CPU, must increase
fnd_gfx_status fnd_gfx_timeline_wait       (fnd_gfx_timeline*, uint64_t value);       // CPU wait until value is reached
fnd_gfx_status fnd_gfx_timeline_query_value(fnd_gfx_timeline*, uint64_t* out_value);  // highest reached value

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

// Returns the first failing command's status when recording fails
fnd_gfx_status fnd_gfx_create_commands(fnd_gfx_commands** commands, fnd_gfx_hardware*, const fnd_gfx_commands_create_info* info);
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
fnd_gfx_status fnd_gfx_commands_submit(uint32_t count, fnd_gfx_commands* const* lists, const fnd_gfx_submit_info* info);

// ==========================
// Staging
// Host visible memory, only used by copy commands

typedef struct fnd_gfx_staging_create_info {
    uint64_t bytes;
} fnd_gfx_staging_create_info;

typedef struct fnd_gfx_staging fnd_gfx_staging;
fnd_gfx_status fnd_gfx_create_staging(fnd_gfx_staging** staging, fnd_gfx_hardware*, const fnd_gfx_staging_create_info* info);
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
fnd_gfx_status fnd_gfx_create_buffer(fnd_gfx_buffer** buffer, fnd_gfx_hardware*, const fnd_gfx_buffer_create_info* info);
void fnd_gfx_free_buffer(fnd_gfx_buffer*);

uint64_t fnd_gfx_buffer_query_bytes(fnd_gfx_buffer*);

// shader index, type is uniform_buffer or storage_buffer and must match usage
fnd_gfx_status fnd_gfx_buffer_bind(fnd_gfx_buffer*, fnd_gfx_resource_type type, uint32_t* out_index);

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
    uint32_t                    mip_levels;     // at least 1, at most log2(largest dimension) + 1
} fnd_gfx_texture_create_info;

typedef struct fnd_gfx_texture fnd_gfx_texture;
fnd_gfx_status fnd_gfx_create_texture(fnd_gfx_texture** texture, fnd_gfx_hardware*, const fnd_gfx_texture_create_info* info);
void fnd_gfx_free_texture(fnd_gfx_texture*);   // window images are ignored, their window owns them

fnd_gfx_texture_dimensions fnd_gfx_texture_query_dimensions(fnd_gfx_texture*);
fnd_gfx_texture_format     fnd_gfx_texture_query_format(fnd_gfx_texture*);

// shader index, type is sampled_texture or storage_texture and must match usage
fnd_gfx_status fnd_gfx_texture_bind(fnd_gfx_texture*, fnd_gfx_resource_type type, uint32_t* out_index);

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
fnd_gfx_status fnd_gfx_create_sampler(fnd_gfx_sampler** sampler, fnd_gfx_hardware*, const fnd_gfx_sampler_create_info* info);
void fnd_gfx_free_sampler(fnd_gfx_sampler*);

fnd_gfx_status fnd_gfx_sampler_bind(fnd_gfx_sampler*, uint32_t* out_index);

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
fnd_gfx_status fnd_gfx_create_shader(fnd_gfx_shader** shader, fnd_gfx_hardware*, const fnd_gfx_shader_create_info* info);
void fnd_gfx_free_shader(fnd_gfx_shader*);

// ===========================
// Pipeline
// Graphics pipelines pull vertices in shaders, viewport and scissors are set by commands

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
    const fnd_gfx_texture_format*   color_attachments_formats;  // undefined marks an unused attachment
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
    fnd_gfx_cull_mode   cull_mode;              // front face is counter clockwise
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

typedef struct fnd_gfx_graphics_pipeline_create_info {
    fnd_gfx_shader*                         shaders[fnd_gfx_shader_stage_count];   // vertex required
    fnd_gfx_pipeline_attachment_state       attachment_state;
    fnd_gfx_pipeline_input_assembler_state  input_assembler_state;
    fnd_gfx_pipeline_rasterizer_state       rasterizer_state;
    fnd_gfx_pipeline_blend_state            blend_state;
    fnd_gfx_pipeline_depth_stencil_state    depth_stencil_state;
} fnd_gfx_graphics_pipeline_create_info;

typedef struct fnd_gfx_compute_pipeline_create_info {
    fnd_gfx_shader* shader;     // compute shader
} fnd_gfx_compute_pipeline_create_info;

typedef struct fnd_gfx_pipeline fnd_gfx_pipeline;
fnd_gfx_status fnd_gfx_create_graphics_pipeline(fnd_gfx_pipeline** pipeline, fnd_gfx_hardware*, const fnd_gfx_graphics_pipeline_create_info* info);
fnd_gfx_status fnd_gfx_create_compute_pipeline (fnd_gfx_pipeline** pipeline, fnd_gfx_hardware*, const fnd_gfx_compute_pipeline_create_info* info);
void fnd_gfx_free_pipeline(fnd_gfx_pipeline*);

// ===========================
// Window

typedef struct fnd_gfx_window_create_info {
    const char* title;          // window title
    uint32_t    width;          // desired window width, 1 to INT32_MAX
    uint32_t    height;         // desired window height, 1 to INT32_MAX
    uint32_t    image_count;    // desired swapchain images
    int         disable_vsync;  // 0: presents at the display refresh rate; 1: uncapped mailbox, tear-free, vsync where unavailable
} fnd_gfx_window_create_info;

typedef struct fnd_gfx_window fnd_gfx_window;
fnd_gfx_status fnd_gfx_create_window(fnd_gfx_window** window, fnd_gfx_hardware*, const fnd_gfx_window_create_info* info);
void fnd_gfx_free_window(fnd_gfx_window*);

int  fnd_gfx_window_query_shall_close(fnd_gfx_window*);
int  fnd_gfx_window_query_is_focused (fnd_gfx_window*);
void fnd_gfx_window_query_cursor_pos (fnd_gfx_window*, int* xpos, int* ypos);
void fnd_gfx_window_query_input      (fnd_gfx_window*, int* left_pressed, int* right_pressed, float* scroll);    // scroll since last acquire
void fnd_gfx_window_query_size       (fnd_gfx_window*, uint32_t* width, uint32_t* height);                      // swapchain size, 0 when minimized

// Polls input and acquires an image, signal_timeline reaches signal_value once the image can be rendered.
// Use a timeline signaled only by acquires: acquires may complete before earlier rendering does.
// err_not_ready when no image is available this frame (minimized, swapchain rebuilt); returns at once, so sleep before retrying.
// Acquired image starts in fnd_gfx_use_none and must be in fnd_gfx_use_present when presented.
// If an image was acquired but signaling failed (e.g. out of memory), the next call retries and returns that image.
fnd_gfx_status fnd_gfx_window_acquire(fnd_gfx_window*, fnd_gfx_timeline* signal_timeline, uint64_t signal_value, uint32_t* out_index);

typedef struct fnd_gfx_present_info {
    uint32_t                    image_index;
    uint32_t                    wait_count;
    fnd_gfx_timeline* const*    wait_timelines;
    const uint64_t*             wait_values;
} fnd_gfx_present_info;

fnd_gfx_status fnd_gfx_window_present(fnd_gfx_window*, const fnd_gfx_present_info* info);

// image valid until next acquire
fnd_gfx_status          fnd_gfx_window_query_image (fnd_gfx_window*, uint32_t image_index, fnd_gfx_texture** out_image);
fnd_gfx_texture_format  fnd_gfx_window_query_format(fnd_gfx_window*);

// ===========================
// General Commands (cmd)
// Only inside recorder callback, on the list it received, outside rendering unless noted

// Declare resource use change, orders accesses and changes texture layout; use must match resource usage
fnd_gfx_status fnd_gfx_cmd_use_buffer (fnd_gfx_commands*, fnd_gfx_buffer*,  fnd_gfx_use before, fnd_gfx_use after);
fnd_gfx_status fnd_gfx_cmd_use_texture(fnd_gfx_commands*, fnd_gfx_texture*, fnd_gfx_use before, fnd_gfx_use after);

// Shader constants, offset and bytes multiple of 4, compute and graphics domains, also inside rendering
fnd_gfx_status fnd_gfx_cmd_write_constants(fnd_gfx_commands*, uint32_t offset, uint32_t bytes, const void* data);

// Graphics pipelines need graphics domain, compute pipelines compute or graphics; also inside rendering
fnd_gfx_status fnd_gfx_cmd_bind_pipeline(fnd_gfx_commands*, fnd_gfx_pipeline* pipeline);

// ===========================
// Transfer Commands (tcmd)

typedef struct fnd_gfx_texture_region {
    uint32_t                    mip_level;
    uint32_t                    array_layer;
    fnd_gfx_texture_dimensions  offset;
    fnd_gfx_texture_dimensions  size;
} fnd_gfx_texture_region;

fnd_gfx_status fnd_gfx_tcmd_copy_staging_to_buffer(
    fnd_gfx_commands*   commands,
    fnd_gfx_staging*    source,
    fnd_gfx_buffer*     target,
    uint64_t            source_offset,
    uint64_t            target_offset,
    uint64_t            bytes
);

fnd_gfx_status fnd_gfx_tcmd_copy_buffer_to_staging(
    fnd_gfx_commands*   commands,
    fnd_gfx_buffer*     source,
    fnd_gfx_staging*    target,
    uint64_t            source_offset,
    uint64_t            target_offset,
    uint64_t            bytes
);

// ranges of the same buffer must not overlap
fnd_gfx_status fnd_gfx_tcmd_copy_buffer_to_buffer(
    fnd_gfx_commands*   commands,
    fnd_gfx_buffer*     source,
    fnd_gfx_buffer*     target,
    uint64_t            source_offset,
    uint64_t            target_offset,
    uint64_t            bytes
);

// staging data is tightly packed, offset aligned to texel bytes (4 for depth and on transfer only hardware queues)
// region in hardware copy granularity unless it reaches the mip edge; depth uploads need the graphics domain
fnd_gfx_status fnd_gfx_tcmd_copy_staging_to_texture(
    fnd_gfx_commands*       commands,
    fnd_gfx_staging*        source,
    fnd_gfx_texture*        target,
    uint64_t                source_offset,
    fnd_gfx_texture_region  target_region
);

fnd_gfx_status fnd_gfx_tcmd_copy_texture_to_staging(
    fnd_gfx_commands*       commands,
    fnd_gfx_texture*        source,
    fnd_gfx_staging*        target,
    fnd_gfx_texture_region  source_region,
    uint64_t                target_offset
);

// ===========================
// Compute Commands (ccmd)
// Compute and graphics domains, outside rendering, needs bound compute pipeline

fnd_gfx_status fnd_gfx_ccmd_dispatch(fnd_gfx_commands*, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z);

// ===========================
// Graphics Commands (gcmd)
// Graphics domain only

typedef struct fnd_gfx_gcmd_rendering_attachment_info {
    fnd_gfx_texture*    texture;        // mip 0, layer 0 is rendered; NULL color texture marks an unused attachment
    fnd_gfx_load_op     load_op;
    fnd_gfx_store_op    store_op;
    fnd_gfx_color       clear_color;    // color attachments
    float               clear_depth;    // depth stencil attachment
    uint32_t            clear_stencil;  // depth stencil attachment
} fnd_gfx_gcmd_rendering_attachment_info;

typedef struct fnd_gfx_gcmd_rendering_info {
    uint32_t                                        area_offset_x, area_offset_y;
    uint32_t                                        area_width, area_height;    // area must lie inside every attachment
    uint32_t                                        color_attachments_count;
    const fnd_gfx_gcmd_rendering_attachment_info*   color_attachments;
    const fnd_gfx_gcmd_rendering_attachment_info*   depth_stencil_attachment;   // nullable
} fnd_gfx_gcmd_rendering_info;

// Rendering must be finished before recording ends
fnd_gfx_status fnd_gfx_gcmd_begin_rendering (fnd_gfx_commands*, const fnd_gfx_gcmd_rendering_info* info);
fnd_gfx_status fnd_gfx_gcmd_finish_rendering(fnd_gfx_commands*);

// Inside rendering, needs bound graphics pipeline matching rendering attachment formats, viewport and scissors
fnd_gfx_status fnd_gfx_gcmd_draw(
    fnd_gfx_commands*   commands,
    uint32_t            vertices_base,
    uint32_t            vertices_count,
    uint32_t            instances_base,
    uint32_t            instances_count
);

// Scissors end at most at INT32_MAX
fnd_gfx_status fnd_gfx_gcmd_set_scissors(
    fnd_gfx_commands*   commands,
    uint32_t root_x,    uint32_t root_y,
    uint32_t width,     uint32_t height
);

// Non-zero size within hardware viewport limits
fnd_gfx_status fnd_gfx_gcmd_set_viewport(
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

#if defined(FUNDATIO_GRAPHICS_IMPL) && !defined(FUNDATIO_GRAPHICS_IMPL_INCLUDED)
#define FUNDATIO_GRAPHICS_IMPL_INCLUDED
#ifdef FUNDATIO_GRAPHICS_VULKAN

// ===========================
// Dependency

#include <stdlib.h>
#include <string.h>

#include "../../../depedency/volk/volk.h"
#include "../../../depedency/volk/volk.c"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "fundatio/algorithm/partitioner.h"
#include "fundatio/platform/threads.h"

// 64-bit only, size_t holds every VkDeviceSize
typedef char assert_64bit[sizeof(size_t) == sizeof(uint64_t) ? 1 : -1];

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
#define WINDOW_MAX_SURFACE_FORMATS  64
#define WINDOW_MAX_PRESENT_MODES    16

#ifdef FUNDATIO_GRAPHICS_VALIDATE
    static const char* const validation_layers[] = {"VK_LAYER_KHRONOS_validation"};
    static const uint32_t    validation_layers_count = 1;
#else
    static const char* const* const validation_layers = NULL;
    static const uint32_t           validation_layers_count = 0;
#endif

static uint32_t min_u32(uint32_t l, uint32_t r) { return l < r ? l : r; }
static uint32_t max_u32(uint32_t l, uint32_t r) { return l > r ? l : r; }

// a + b <= limit, without overflow
static int range_fits(uint64_t a, uint64_t b, uint64_t limit) { return a <= limit && b <= limit - a; }

static fnd_gfx_status status_from_vk(VkResult result) {
    switch (result) {
    case VK_SUCCESS:                        return fnd_gfx_status_ok;
    case VK_ERROR_OUT_OF_HOST_MEMORY:       return fnd_gfx_status_err_out_of_host_memory;
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
    case VK_ERROR_OUT_OF_POOL_MEMORY:
    case VK_ERROR_FRAGMENTED_POOL:
    case VK_ERROR_FRAGMENTATION:            return fnd_gfx_status_err_out_of_device_memory;
    case VK_ERROR_DEVICE_LOST:              return fnd_gfx_status_err_device_lost;
    case VK_ERROR_LAYER_NOT_PRESENT:
    case VK_ERROR_EXTENSION_NOT_PRESENT:
    case VK_ERROR_FEATURE_NOT_PRESENT:
    case VK_ERROR_INCOMPATIBLE_DRIVER:
    case VK_ERROR_FORMAT_NOT_SUPPORTED:     return fnd_gfx_status_err_unsupported;
    case VK_ERROR_OUT_OF_DATE_KHR:          return fnd_gfx_status_err_not_ready;
    case VK_ERROR_INITIALIZATION_FAILED:
    case VK_ERROR_SURFACE_LOST_KHR:
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return fnd_gfx_status_err_platform;
    default:                                return fnd_gfx_status_err_driver;
    }
}

// ===========================
// Conversions
// Every table is indexed only after TABLE_HAS check of the user value

#define TABLE_HAS(table, value) ((uint32_t)(value) < sizeof(table) / sizeof(*(table)))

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

// Instance extension when device is VK_NULL_HANDLE, device extension otherwise
static VkResult enumerate_extensions(VkPhysicalDevice device, uint32_t* count, VkExtensionProperties* out) {
    return device ? vkEnumerateDeviceExtensionProperties(device, NULL, count, out) : vkEnumerateInstanceExtensionProperties(NULL, count, out);
}

static int extension_available(VkPhysicalDevice device, const char* name) {
    uint32_t count = 0; if (enumerate_extensions(device, &count, NULL) != VK_SUCCESS || !count) return 0;
    VkExtensionProperties* extensions = malloc(count * sizeof(VkExtensionProperties)); if (!extensions) return 0;

    int found = 0;
    if (enumerate_extensions(device, &count, extensions) >= VK_SUCCESS) {
        for (uint32_t i = 0; i < count && !found; i++) found = strcmp(extensions[i].extensionName, name) == 0;
    }
    free(extensions); return found;
}

fnd_gfx_status fnd_gfx_create_library(fnd_gfx_library** out, const fnd_gfx_library_create_info* info) {
    if (!out)           return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!info)          return fnd_gfx_status_err_invalid_argument;
    if (live_library)   return fnd_gfx_status_err_invalid_state;    // one library at a time

    if (!volk_loaded) {
        if (volkInitialize() != VK_SUCCESS) return fnd_gfx_status_err_platform;
        volk_loaded = 1;
    }
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3) return fnd_gfx_status_err_unsupported;

    fnd_gfx_library* library = calloc(1, sizeof(fnd_gfx_library));
    if (!library) return fnd_gfx_status_err_out_of_host_memory;

    fnd_gfx_status        status = fnd_gfx_status_err_platform;
    const char*           extensions[LIBRARY_MAX_EXTENSIONS];
    uint32_t              extensions_count = 0;
    VkInstanceCreateFlags flags = 0;

    // Windowing platform, one slot stays free for portability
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
    if (extension_available(VK_NULL_HANDLE, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        extensions[extensions_count++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
        flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }

    VkResult result = vkCreateInstance(&(VkInstanceCreateInfo){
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
    }, NULL, &library->instance);
    if (result != VK_SUCCESS) { library->instance = VK_NULL_HANDLE; status = status_from_vk(result); goto _fail; }
    volkLoadInstance(library->instance);

    // Cache devices, VK_INCOMPLETE truncates to LIBRARY_MAX_DEVICES
    library->device_count = LIBRARY_MAX_DEVICES;
    result = vkEnumeratePhysicalDevices(library->instance, &library->device_count, library->devices);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) { status = status_from_vk(result); goto _fail; }
    for (uint32_t i = 0; i < library->device_count; i++) vkGetPhysicalDeviceProperties(library->devices[i], &library->properties[i]);

    live_library = library;
    *out = library;
    return fnd_gfx_status_ok;

_fail: fnd_gfx_free_library(library); return status;
}

void fnd_gfx_free_library(fnd_gfx_library* library) {
    if (!library) return;
    if (library->instance)  vkDestroyInstance(library->instance, NULL);
    if (library->windowing) glfwTerminate();
    if (live_library == library) live_library = NULL;
    free(library);
}

uint32_t fnd_gfx_library_query_hardware_count(fnd_gfx_library* library) {
    return library ? library->device_count : 0;
}

fnd_gfx_status fnd_gfx_library_query_hardware_name(fnd_gfx_library* library, uint32_t index, const char** out_name) {
    if (!out_name)                                  return fnd_gfx_status_err_invalid_argument;
    *out_name = NULL;
    if (!library || index >= library->device_count) return fnd_gfx_status_err_invalid_argument;
    *out_name = library->properties[index].deviceName;
    return fnd_gfx_status_ok;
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

// Base requirements, dynamic rendering, synchronization2 and timelines are core 1.3
fnd_gfx_status fnd_gfx_library_query_hardware_support(fnd_gfx_library* library, uint32_t index) {
    if (!library || index >= library->device_count)                   return fnd_gfx_status_err_invalid_argument;
    if (library->properties[index].apiVersion < VK_API_VERSION_1_3)  return fnd_gfx_status_err_unsupported;

    device_features f; init_device_features(&f);
    vkGetPhysicalDeviceFeatures2(library->devices[index], &f.core);

    int supported = f.v12.runtimeDescriptorArray
        && f.v12.descriptorBindingPartiallyBound
        && f.v12.descriptorBindingUpdateUnusedWhilePending
        && f.v12.descriptorBindingStorageBufferUpdateAfterBind
        && f.v12.descriptorBindingSampledImageUpdateAfterBind
        && f.v12.shaderStorageBufferArrayNonUniformIndexing
        && f.v12.shaderSampledImageArrayNonUniformIndexing;
    return supported ? fnd_gfx_status_ok : fnd_gfx_status_err_unsupported;
}

static uint32_t query_families(VkPhysicalDevice device, VkQueueFamilyProperties families[HARDWARE_MAX_FAMILIES]) {
    uint32_t count = HARDWARE_MAX_FAMILIES;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families);
    return count;
}

fnd_gfx_status fnd_gfx_library_query_hardware_windowing_support(fnd_gfx_library* library, uint32_t index) {
    if (!library || index >= library->device_count) return fnd_gfx_status_err_invalid_argument;
    if (!library->windowing)                        return fnd_gfx_status_err_invalid_state;
    VkPhysicalDevice device = library->devices[index];
    if (!extension_available(device, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) return fnd_gfx_status_err_unsupported;

    VkQueueFamilyProperties families[HARDWARE_MAX_FAMILIES];
    uint32_t families_count = query_families(device, families);
    for (uint32_t f = 0; f < families_count; f++) {
        if (glfwGetPhysicalDevicePresentationSupport(library->instance, device, f)) return fnd_gfx_status_ok;
    }
    return fnd_gfx_status_err_unsupported;
}

// Dedicated family per domain, UINT32_MAX if none; graphics family must also compute
static void find_dedicated_families(const VkQueueFamilyProperties* families, uint32_t count, uint32_t out[fnd_gfx_command_domain_count]) {
    for (uint32_t d = 0; d < fnd_gfx_command_domain_count; d++) out[d] = UINT32_MAX;
    for (uint32_t i = 0; i < count; i++) {
        VkQueueFlags flags = families[i].queueFlags;
        int g = (flags & VK_QUEUE_GRAPHICS_BIT) != 0;
        int c = (flags & VK_QUEUE_COMPUTE_BIT)  != 0;
        int t = (flags & VK_QUEUE_TRANSFER_BIT) != 0;
        uint32_t domain = g && c ? fnd_gfx_command_domain_graphics
                        : g      ? UINT32_MAX
                        : c      ? fnd_gfx_command_domain_compute
                        : t      ? fnd_gfx_command_domain_transfer : UINT32_MAX;
        if (domain != UINT32_MAX && out[domain] == UINT32_MAX) out[domain] = i;
    }
}

// Domains fall back to more capable families: transfer -> compute -> graphics
static uint32_t domain_family(const uint32_t dedicated[fnd_gfx_command_domain_count], fnd_gfx_command_domain domain) {
    for (uint32_t d = domain; d < fnd_gfx_command_domain_count; d++) if (dedicated[d] != UINT32_MAX) return dedicated[d];
    return UINT32_MAX;
}

fnd_gfx_status fnd_gfx_library_query_hardware_concurrent_work_groups(fnd_gfx_library* library, uint32_t index, fnd_gfx_command_domain domain, uint8_t* out_count) {
    if (!out_count) return fnd_gfx_status_err_invalid_argument;
    *out_count = 0;
    if (!library || index >= library->device_count || (uint32_t)domain >= fnd_gfx_command_domain_count) return fnd_gfx_status_err_invalid_argument;

    VkQueueFamilyProperties families[HARDWARE_MAX_FAMILIES];
    uint32_t families_count = query_families(library->devices[index], families);

    uint32_t dedicated[fnd_gfx_command_domain_count]; find_dedicated_families(families, families_count, dedicated);
    uint32_t family = domain_family(dedicated, domain);
    *out_count = family == UINT32_MAX ? 0 : (uint8_t)min_u32(families[family].queueCount, UINT8_MAX);
    return fnd_gfx_status_ok;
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
    uint32_t                allocations;    // live partitions, empty pools are released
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
    VkDeviceSize                        max_buffer_bytes;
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
    uint32_t            copy_align      [fnd_gfx_command_domain_count];    // buffer offset alignment of texture copies, 4 on transfer only families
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

static fnd_gfx_status queue_submit(hardware_queue* queue, const VkSubmitInfo2* submit) {
    fnd_thr_mutex_lock(queue->mutex);
    VkResult result = vkQueueSubmit2(queue->queue, 1, submit, VK_NULL_HANDLE);
    fnd_thr_mutex_unlock(queue->mutex);
    return status_from_vk(result);
}

// Per stage limits apply to every stage of the shared set, per set limits to the set itself
static int check_resource_limits(const VkPhysicalDeviceVulkan12Properties* p, const uint32_t limit[fnd_gfx_resource_type_count]) {
    const uint32_t ub = limit[fnd_gfx_resource_type_uniform_buffer],  sb = limit[fnd_gfx_resource_type_storage_buffer];
    const uint32_t st = limit[fnd_gfx_resource_type_sampled_texture], tt = limit[fnd_gfx_resource_type_storage_texture];
    const uint32_t sm = limit[fnd_gfx_resource_type_sampler];
    uint64_t resources = (uint64_t)ub + sb + st + tt;
    uint64_t total     = resources + sm;

    return ub <= p->maxPerStageDescriptorUpdateAfterBindUniformBuffers   && ub <= p->maxDescriptorSetUpdateAfterBindUniformBuffers
        && sb <= p->maxPerStageDescriptorUpdateAfterBindStorageBuffers   && sb <= p->maxDescriptorSetUpdateAfterBindStorageBuffers
        && st <= p->maxPerStageDescriptorUpdateAfterBindSampledImages    && st <= p->maxDescriptorSetUpdateAfterBindSampledImages
        && tt <= p->maxPerStageDescriptorUpdateAfterBindStorageImages    && tt <= p->maxDescriptorSetUpdateAfterBindStorageImages
        && sm <= p->maxPerStageDescriptorUpdateAfterBindSamplers         && sm <= p->maxDescriptorSetUpdateAfterBindSamplers
        && resources <= p->maxPerStageUpdateAfterBindResources
        && total     <= p->maxUpdateAfterBindDescriptorsInAllPools;
}

typedef struct queue_plan {
    uint32_t family_count;
    uint32_t family_queues[HARDWARE_MAX_FAMILIES];          // queues created per family
    uint32_t domain_family[fnd_gfx_command_domain_count];   // UINT32_MAX when disabled
    uint32_t present_family;                                // UINT32_MAX without windowing
} queue_plan;

static int plan_queues(
    fnd_gfx_library* library, VkPhysicalDevice device, const fnd_gfx_hardware_create_info* info,
    const VkQueueFamilyProperties* families, uint32_t families_count, queue_plan* plan
) {
    *plan = (queue_plan){.family_count = families_count, .present_family = UINT32_MAX};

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

static fnd_gfx_status hardware_init_memory(fnd_gfx_hardware* hardware);
static void           hardware_free_memory(fnd_gfx_hardware* hardware);
static fnd_gfx_status hardware_init_shader_access(fnd_gfx_hardware* hardware, const uint32_t limit[fnd_gfx_resource_type_count]);
static void           hardware_free_shader_access(fnd_gfx_hardware* hardware);

fnd_gfx_status fnd_gfx_create_hardware(fnd_gfx_hardware** out, fnd_gfx_library* library, const fnd_gfx_hardware_create_info* info) {
    if (!out)               return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!library || !info)  return fnd_gfx_status_err_invalid_argument;

    uint32_t       index  = info->hardware_index;
    fnd_gfx_status status = fnd_gfx_library_query_hardware_support(library, index);
    if (status) return status;
    if (info->enable_windowing && (status = fnd_gfx_library_query_hardware_windowing_support(library, index))) return status;

    VkPhysicalDevice                   physical_device = library->devices[index];
    VkPhysicalDeviceVulkan13Properties v13_properties  = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
    VkPhysicalDeviceVulkan12Properties v12_properties  = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES, .pNext = &v13_properties};
    vkGetPhysicalDeviceProperties2(physical_device, &(VkPhysicalDeviceProperties2){
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &v12_properties
    });
    if (!check_resource_limits(&v12_properties, info->shader_resources_limit)) return fnd_gfx_status_err_unsupported;

    fnd_gfx_hardware* hardware = calloc(1, sizeof(fnd_gfx_hardware));
    if (!hardware) return fnd_gfx_status_err_out_of_host_memory;
    hardware->library           = library;
    hardware->physical_device   = physical_device;
    hardware->limits            = library->properties[index].limits;
    hardware->max_buffer_bytes  = v13_properties.maxBufferSize;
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
    status = fnd_gfx_status_err_unsupported;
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
    VkQueueFamilyProperties families[HARDWARE_MAX_FAMILIES];
    uint32_t                families_count = query_families(physical_device, families);
    queue_plan plan; if (!plan_queues(library, physical_device, info, families, families_count, &plan)) goto _fail;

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
    status = fnd_gfx_status_err_invalid_argument;
    if (hardware->queue_count == 0) goto _fail;    // no work groups requested

    // Device
    const char* extensions[2]; uint32_t extensions_count = 0;
    if (info->enable_windowing) extensions[extensions_count++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (extension_available(physical_device, "VK_KHR_portability_subset")) extensions[extensions_count++] = "VK_KHR_portability_subset";

    VkDevice device = VK_NULL_HANDLE;
    VkResult result = vkCreateDevice(physical_device, &(VkDeviceCreateInfo){
        .sType                      = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext                      = &enabled.core,
        .queueCreateInfoCount       = queue_infos_count,
        .pQueueCreateInfos          = queue_infos,
        .enabledExtensionCount      = extensions_count,
        .ppEnabledExtensionNames    = extensions,
    }, NULL, &device);
    if ((status = status_from_vk(result))) goto _fail;
    hardware->device = device;

    // Pull queues
    status = fnd_gfx_status_err_out_of_host_memory;
    hardware->queues = calloc(hardware->queue_count, sizeof(hardware_queue));
    if (!hardware->queues) goto _fail;
    for (uint32_t f = 0; f < plan.family_count; f++) {
        for (uint32_t q = 0; q < plan.family_queues[f]; q++) {
            hardware_queue* queue = &hardware->queues[family_offset[f] + q];
            vkGetDeviceQueue(hardware->device, f, q, &queue->queue);
            if (fnd_thr_create_mutex(&queue->mutex)) goto _fail;
        }
    }

    // Map work groups to queues, more work groups than queues alias round robin
    for (uint32_t d = 0; d < fnd_gfx_command_domain_count; d++) {
        uint32_t f = hardware->domain_family[d] = plan.domain_family[d];
        if (f == UINT32_MAX) continue;

        int transfer_only = !(families[f].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT));
        hardware->copy_granularity[d] = families[f].minImageTransferGranularity;
        hardware->copy_align[d]       = transfer_only ? 4 : 1;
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

    if ((status = hardware_init_memory(hardware)))                                      goto _fail;
    if ((status = hardware_init_shader_access(hardware, info->shader_resources_limit))) goto _fail;
    *out = hardware;
    return fnd_gfx_status_ok;

_fail: fnd_gfx_free_hardware(hardware); return status;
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
    for (uint32_t q = 0; q < hardware->queue_count && hardware->queues; q++) fnd_thr_free_mutex(hardware->queues[q].mutex);
    free(hardware->queues);
    free(hardware);
}

fnd_gfx_status fnd_gfx_hardware_wait_idle(fnd_gfx_hardware* hardware) {
    if (!hardware) return fnd_gfx_status_err_invalid_argument;
    for (uint32_t q = 0; q < hardware->queue_count; q++) fnd_thr_mutex_lock(hardware->queues[q].mutex);
    VkResult result = vkDeviceWaitIdle(hardware->device);
    for (uint32_t q = hardware->queue_count; q > 0; q--) fnd_thr_mutex_unlock(hardware->queues[q - 1].mutex);
    return status_from_vk(result);
}

// ===========================
// Memory Allocation
// Hardware owned, thread safe per (type, kind)

static fnd_gfx_status hardware_init_memory(fnd_gfx_hardware* hardware) {
    for (uint32_t t = 0; t < hardware->memory_properties.memoryTypeCount; t++) {
        for (uint32_t k = 0; k < memory_kind_count; k++) {
            if (fnd_thr_create_mutex(&hardware->memory_allocators[t][k].mutex)) return fnd_gfx_status_err_out_of_host_memory;
        }
    }
    return fnd_gfx_status_ok;
}

static void free_memory_pool(VkDevice device, memory_pool* pool) {
    vkFreeMemory(device, pool->memory, NULL);    // implicitly unmaps
    fnd_par_free_partitioner(pool->partitioner);
    free(pool);
}

static void hardware_free_memory(fnd_gfx_hardware* hardware) {
    for (uint32_t t = 0; t < VK_MAX_MEMORY_TYPES; t++) {
        for (uint32_t k = 0; k < memory_kind_count; k++) {
            memory_allocator* allocator = &hardware->memory_allocators[t][k];
            while (allocator->first_pool) {
                memory_pool* pool = allocator->first_pool; allocator->first_pool = pool->next;
                free_memory_pool(hardware->device, pool);
            }
            fnd_thr_free_mutex(allocator->mutex);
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

    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (vkAllocateMemory(hardware->device, &(VkMemoryAllocateInfo){
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = bytes, .memoryTypeIndex = type
    }, NULL, &memory) != VK_SUCCESS) { free(pool); return NULL; }
    pool->memory = memory;

    if (memory_type.propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        if (vkMapMemory(hardware->device, pool->memory, 0, VK_WHOLE_SIZE, 0, &pool->mapped) != VK_SUCCESS) goto _fail;
    }

    if (fnd_par_create_partitioner(&pool->partitioner, &(fnd_par_partitioner_create_info){.memory_bytes = (size_t)bytes})) goto _fail;
    return pool;

_fail:
    vkFreeMemory(hardware->device, pool->memory, NULL);
    free(pool); return NULL;
}

static int allocate_from_type(fnd_gfx_hardware* hardware, uint32_t type, memory_kind kind, VkMemoryRequirements requirements, memory_allocation* out) {
    memory_allocator*  allocator = &hardware->memory_allocators[type][kind];
    fnd_par_partition* partition = NULL;
    memory_pool*       pool      = NULL;

    fnd_thr_mutex_lock(allocator->mutex);

    for (pool = allocator->first_pool; pool; pool = pool->next) {
        if (!fnd_par_partitioner_alloc_partition(pool->partitioner, (size_t)requirements.size, (size_t)requirements.alignment, &partition)) break;
    }

    // Offset 0 of a fresh pool fits any alignment, so a pool of at least size always fits
    if (!partition && (pool = create_memory_pool(hardware, type, requirements.size))) {
        fnd_par_partitioner_alloc_partition(pool->partitioner, (size_t)requirements.size, (size_t)requirements.alignment, &partition);
        if (partition) { pool->next = allocator->first_pool; allocator->first_pool = pool; }
        else           { free_memory_pool(hardware->device, pool); pool = NULL; }
    }
    if (partition) pool->allocations++;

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

// Empty pools go back to the driver, except the allocator's last one to avoid allocation churn
static void hardware_release_memory(fnd_gfx_hardware* hardware, memory_allocation* allocation) {
    memory_allocator* allocator = allocation->allocator;
    memory_pool*      pool      = allocation->pool;
    if (!allocator) return;

    fnd_thr_mutex_lock(allocator->mutex);
    fnd_par_partitioner_free_partition(pool->partitioner, allocation->partition);
    if (--pool->allocations == 0 && (allocator->first_pool != pool || pool->next)) {
        memory_pool** link = &allocator->first_pool;
        while (*link != pool) link = &(*link)->next;
        *link = pool->next;
        free_memory_pool(hardware->device, pool);
    }
    fnd_thr_mutex_unlock(allocator->mutex);
    *allocation = (memory_allocation){0};
}

// ===========================
// Shader Access
// Hardware owned, thread safe

static fnd_gfx_status hardware_init_shader_access(fnd_gfx_hardware* hardware, const uint32_t limit[fnd_gfx_resource_type_count]) {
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
        total += limit[type];   // Cannot overflow, limits checked against hardware at creation
    }

    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    VkResult result = vkCreateDescriptorSetLayout(hardware->device, &(VkDescriptorSetLayoutCreateInfo){
        .sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext          = &(VkDescriptorSetLayoutBindingFlagsCreateInfo){
            .sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
            .bindingCount   = fnd_gfx_resource_type_count,
            .pBindingFlags  = flags,
        },
        .flags          = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
        .bindingCount   = fnd_gfx_resource_type_count,
        .pBindings      = bindings,
    }, NULL, &layout);
    if (result != VK_SUCCESS) return status_from_vk(result);
    hardware->descriptor_layout = layout;

    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    result = vkCreatePipelineLayout(hardware->device, &(VkPipelineLayoutCreateInfo){
        .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount         = 1,
        .pSetLayouts            = &hardware->descriptor_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges    = &(VkPushConstantRange){VK_SHADER_STAGE_ALL, 0, FND_GFX_MAX_CONSTANTS_BYTES},
    }, NULL, &pipeline_layout);
    if (result != VK_SUCCESS) return status_from_vk(result);
    hardware->pipeline_layout = pipeline_layout;

    if (fnd_thr_create_mutex(&hardware->bindless_mutex)) return fnd_gfx_status_err_out_of_host_memory;
    if (total == 0) return fnd_gfx_status_ok;   // no shader resources, no set

    VkDescriptorPool pool = VK_NULL_HANDLE;
    result = vkCreateDescriptorPool(hardware->device, &(VkDescriptorPoolCreateInfo){
        .sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .flags          = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
        .maxSets        = 1,
        .poolSizeCount  = sizes_count,
        .pPoolSizes     = sizes,
    }, NULL, &pool);
    if (result != VK_SUCCESS) return status_from_vk(result);
    hardware->descriptor_pool = pool;

    VkDescriptorSet set = VK_NULL_HANDLE;
    result = vkAllocateDescriptorSets(hardware->device, &(VkDescriptorSetAllocateInfo){
        .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool     = hardware->descriptor_pool,
        .descriptorSetCount = 1,
        .pSetLayouts        = &hardware->descriptor_layout,
    }, &set);
    if (result != VK_SUCCESS) return status_from_vk(result);
    hardware->descriptor_set = set;

    // Stacks pop lowest index first
    if (!(hardware->bindless_free = malloc(total * sizeof(uint32_t)))) return fnd_gfx_status_err_out_of_host_memory;
    for (uint32_t type = 0; type < fnd_gfx_resource_type_count; type++) {
        uint32_t* stack = hardware->bindless_free + hardware->bindless_free_offset[type];
        for (uint32_t i = 0; i < limit[type]; i++) stack[i] = limit[type] - 1 - i;
    }
    return fnd_gfx_status_ok;
}

static void hardware_free_shader_access(fnd_gfx_hardware* hardware) {
    vkDestroyDescriptorPool     (hardware->device, hardware->descriptor_pool,   NULL);
    vkDestroyPipelineLayout     (hardware->device, hardware->pipeline_layout,   NULL);
    vkDestroyDescriptorSetLayout(hardware->device, hardware->descriptor_layout, NULL);
    fnd_thr_free_mutex(hardware->bindless_mutex);
    free(hardware->bindless_free);
}

static fnd_gfx_status hardware_bind(
    fnd_gfx_hardware* hardware, bind_cache* cache, fnd_gfx_resource_type type,
    const VkDescriptorBufferInfo* buffer_info, const VkDescriptorImageInfo* image_info, uint32_t* out_index
) {
    fnd_gfx_status status = fnd_gfx_status_ok;
    fnd_thr_mutex_lock(hardware->bindless_mutex);

    if (cache->mask & (1u << type)) {
        *out_index = cache->indices[type];
    }
    else if (hardware->bindless_free_count[type]) {
        uint32_t index = hardware->bindless_free[hardware->bindless_free_offset[type] + --hardware->bindless_free_count[type]];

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
        *out_index = index;
    }
    else status = fnd_gfx_status_err_limit_reached;

    fnd_thr_mutex_unlock(hardware->bindless_mutex);
    return status;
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

// Binary semaphore when timeline is 0
static VkResult create_semaphore(VkDevice device, int timeline, uint64_t initial_value, VkSemaphore* out) {
    VkSemaphore semaphore = VK_NULL_HANDLE;
    VkResult    result    = vkCreateSemaphore(device, &(VkSemaphoreCreateInfo){
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = !timeline ? NULL : &(VkSemaphoreTypeCreateInfo){
            .sType          = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
            .semaphoreType  = VK_SEMAPHORE_TYPE_TIMELINE,
            .initialValue   = initial_value,
        },
    }, NULL, &semaphore);
    if (result == VK_SUCCESS) *out = semaphore;
    return result;
}

struct fnd_gfx_timeline {
    fnd_gfx_hardware*   hardware;
    VkSemaphore         semaphore;
};

fnd_gfx_status fnd_gfx_create_timeline(fnd_gfx_timeline** out, fnd_gfx_hardware* hardware, const fnd_gfx_timeline_create_info* info) {
    if (!out)               return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!hardware || !info) return fnd_gfx_status_err_invalid_argument;

    fnd_gfx_timeline* timeline = malloc(sizeof(fnd_gfx_timeline));
    if (!timeline) return fnd_gfx_status_err_out_of_host_memory;
    *timeline = (fnd_gfx_timeline){.hardware = hardware};

    VkResult result = create_semaphore(hardware->device, 1, info->initial_value, &timeline->semaphore);
    if (result != VK_SUCCESS) { free(timeline); return status_from_vk(result); }

    *out = timeline;
    return fnd_gfx_status_ok;
}

void fnd_gfx_free_timeline(fnd_gfx_timeline* timeline) {
    if (!timeline) return;
    vkDestroySemaphore(timeline->hardware->device, timeline->semaphore, NULL);
    free(timeline);
}

fnd_gfx_status fnd_gfx_timeline_signal(fnd_gfx_timeline* timeline, uint64_t value) {
    if (!timeline) return fnd_gfx_status_err_invalid_argument;

    // Spec: value must be greater than the current one
    uint64_t current = 0;
    VkResult result  = vkGetSemaphoreCounterValue(timeline->hardware->device, timeline->semaphore, &current);
    if (result != VK_SUCCESS) return status_from_vk(result);
    if (value <= current)     return fnd_gfx_status_err_invalid_argument;

    return status_from_vk(vkSignalSemaphore(timeline->hardware->device, &(VkSemaphoreSignalInfo){
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = timeline->semaphore, .value = value
    }));
}

fnd_gfx_status fnd_gfx_timeline_wait(fnd_gfx_timeline* timeline, uint64_t value) {
    if (!timeline) return fnd_gfx_status_err_invalid_argument;
    return status_from_vk(vkWaitSemaphores(timeline->hardware->device, &(VkSemaphoreWaitInfo){
        .sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .semaphoreCount = 1,
        .pSemaphores    = &timeline->semaphore,
        .pValues        = &value,
    }, UINT64_MAX));
}

fnd_gfx_status fnd_gfx_timeline_query_value(fnd_gfx_timeline* timeline, uint64_t* out_value) {
    if (!out_value) return fnd_gfx_status_err_invalid_argument;
    *out_value = 0;
    if (!timeline)  return fnd_gfx_status_err_invalid_argument;
    return status_from_vk(vkGetSemaphoreCounterValue(timeline->hardware->device, timeline->semaphore, out_value));
}

// Arrays checked by caller
static void timeline_submit_infos(VkSemaphoreSubmitInfo* out, uint32_t count, fnd_gfx_timeline* const* timelines, const uint64_t* values) {
    for (uint32_t i = 0; i < count; i++) out[i] = (VkSemaphoreSubmitInfo){
        .sType      = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore  = timelines[i]->semaphore,
        .value      = values[i],
        .stageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
    };
}

static int timeline_arrays_valid(uint32_t count, fnd_gfx_timeline* const* timelines, const uint64_t* values) {
    return count <= FND_GFX_MAX_SUBMIT_ITEMS && (!count || (timelines && values));
}

// ===========================
// Pipeline Object
// Defined before command lists, which check bound pipelines against rendering state

struct fnd_gfx_pipeline {
    fnd_gfx_hardware*   hardware;
    VkPipeline          pipeline;
    VkPipelineBindPoint bind_point;

    // Graphics attachment formats, matched against rendering at draw
    uint32_t            color_count;
    VkFormat            color_formats[FND_GFX_MAX_COLOR_ATTACHMENTS];
    VkFormat            depth_format;
    VkFormat            stencil_format;
};

// ===========================
// Command List

struct fnd_gfx_commands {
    fnd_gfx_hardware*       hardware;
    VkCommandBuffer         buffer;
    fnd_gfx_command_domain  domain;
    uint8_t                 aindex;

    // Recording state, reset at every recording
    int                     recording;          // inside the recorder callback
    fnd_gfx_status          status;             // first failure, later commands are skipped
    int                     rendering;
    int                     viewport_set;
    int                     scissors_set;
    const fnd_gfx_pipeline* graphics_pipeline;
    const fnd_gfx_pipeline* compute_pipeline;
    uint32_t                color_count;
    VkFormat                color_formats[FND_GFX_MAX_COLOR_ATTACHMENTS];
    VkFormat                depth_format;
    VkFormat                stencil_format;
};

// Pool slot (aindex, domain) is externally synchronized by contract
static VkCommandPool hardware_command_pool(fnd_gfx_hardware* hardware, fnd_gfx_command_domain domain, uint8_t aindex, VkResult* out_result) {
    VkCommandPool* slot = &hardware->command_pools[aindex][domain];
    *out_result = VK_SUCCESS;
    if (*slot) return *slot;

    VkCommandPool pool = VK_NULL_HANDLE;
    *out_result = vkCreateCommandPool(hardware->device, &(VkCommandPoolCreateInfo){
        .sType              = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags              = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex   = hardware->domain_family[domain],
    }, NULL, &pool);
    if (*out_result == VK_SUCCESS) *slot = pool;
    return *slot;
}

fnd_gfx_status fnd_gfx_create_commands(fnd_gfx_commands** out, fnd_gfx_hardware* hardware, const fnd_gfx_commands_create_info* info) {
    if (!out)  return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!info) return fnd_gfx_status_err_invalid_argument;

    fnd_gfx_commands* list   = info->parent;
    fnd_gfx_status    status = fnd_gfx_status_err_invalid_argument;
    if (!hardware || !info->record) goto _fail;

    if (list) {
        // Reuse parent, it must come from the same allocator
        if (list->hardware != hardware || list->domain != info->domain || list->aindex != info->aindex) goto _fail;
    }
    else {
        if ((uint32_t)info->domain >= fnd_gfx_command_domain_count)        return fnd_gfx_status_err_invalid_argument;
        if (hardware->domain_family[info->domain] == UINT32_MAX)           return fnd_gfx_status_err_invalid_state;

        VkResult      result;
        VkCommandPool pool = hardware_command_pool(hardware, info->domain, info->aindex, &result);
        if (!pool) return status_from_vk(result);

        list = malloc(sizeof(fnd_gfx_commands));
        if (!list) return fnd_gfx_status_err_out_of_host_memory;
        *list = (fnd_gfx_commands){.hardware = hardware, .domain = info->domain, .aindex = info->aindex};

        VkCommandBuffer buffer = VK_NULL_HANDLE;
        result = vkAllocateCommandBuffers(hardware->device, &(VkCommandBufferAllocateInfo){
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool        = pool,
            .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        }, &buffer);
        if (result != VK_SUCCESS) { free(list); return status_from_vk(result); }
        list->buffer = buffer;
    }

    // Begin implicitly resets, lists may be submitted again while pending
    VkResult result = vkBeginCommandBuffer(list->buffer, &(VkCommandBufferBeginInfo){
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT,
    });
    if ((status = status_from_vk(result))) goto _fail;

    // Recording state starts clean
    VkCommandBuffer buffer = list->buffer;
    *list = (fnd_gfx_commands){.hardware = hardware, .buffer = buffer, .domain = list->domain, .aindex = list->aindex, .recording = 1};

    // Bindless set stays bound, all pipelines share one layout
    if (hardware->descriptor_set && list->domain != fnd_gfx_command_domain_transfer) {
        vkCmdBindDescriptorSets(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, hardware->pipeline_layout, 0, 1, &hardware->descriptor_set, 0, NULL);
        if (list->domain == fnd_gfx_command_domain_graphics) {
            vkCmdBindDescriptorSets(buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, hardware->pipeline_layout, 0, 1, &hardware->descriptor_set, 0, NULL);
        }
    }

    info->record(list, info->params);
    list->recording = 0;

    // Failed or unbalanced recording is dropped, never ended
    if (!list->status && list->rendering) list->status = fnd_gfx_status_err_invalid_state;
    if ((status = list->status)) goto _fail;
    if ((status = status_from_vk(vkEndCommandBuffer(buffer)))) goto _fail;

    *out = list;
    return fnd_gfx_status_ok;

_fail: fnd_gfx_free_commands(list); return status;
}

void fnd_gfx_free_commands(fnd_gfx_commands* list) {
    if (!list) return;
    vkFreeCommandBuffers(list->hardware->device, list->hardware->command_pools[list->aindex][list->domain], 1, &list->buffer);
    free(list);
}

fnd_gfx_status fnd_gfx_commands_submit(uint32_t count, fnd_gfx_commands* const* lists, const fnd_gfx_submit_info* info) {
    if (count == 0 || count > FND_GFX_MAX_SUBMIT_ITEMS || !lists || !info)              return fnd_gfx_status_err_invalid_argument;
    if (!timeline_arrays_valid(info->wait_count,   info->wait_timelines,   info->wait_values))      return fnd_gfx_status_err_invalid_argument;
    if (!timeline_arrays_valid(info->signal_count, info->signal_timelines, info->signal_values))    return fnd_gfx_status_err_invalid_argument;

    fnd_gfx_hardware*      hardware = lists[0]->hardware;
    fnd_gfx_command_domain domain   = lists[0]->domain;
    if (info->work_group >= hardware->work_group_count[domain]) return fnd_gfx_status_err_invalid_argument;

    VkCommandBufferSubmitInfo buffers[FND_GFX_MAX_SUBMIT_ITEMS];
    for (uint32_t i = 0; i < count; i++) {
        if (lists[i]->hardware != hardware || lists[i]->domain != domain) return fnd_gfx_status_err_invalid_argument;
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
// Buffer Memory
// Shared by staging and buffers; on failure the caller frees what was set

static fnd_gfx_status create_buffer_memory(
    fnd_gfx_hardware* hardware, VkDeviceSize bytes, VkBufferUsageFlags usage,
    VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred, VkBuffer* out_buffer, memory_allocation* out_allocation
) {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkResult result = vkCreateBuffer(hardware->device, &(VkBufferCreateInfo){
        .sType                  = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size                   = bytes,
        .usage                  = usage,
        .sharingMode            = hardware_sharing_mode(hardware),
        .queueFamilyIndexCount  = hardware->sharing_count,
        .pQueueFamilyIndices    = hardware->sharing_families,
    }, NULL, &buffer);
    if (result != VK_SUCCESS) return status_from_vk(result);
    *out_buffer = buffer;

    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(hardware->device, buffer, &requirements);
    if (!hardware_alloc_memory(hardware, requirements, memory_kind_linear, required, preferred, out_allocation)) {
        return fnd_gfx_status_err_out_of_device_memory;
    }
    return status_from_vk(vkBindBufferMemory(hardware->device, buffer, out_allocation->pool->memory, out_allocation->offset));
}

// ===========================
// Staging

struct fnd_gfx_staging {
    fnd_gfx_hardware*   hardware;
    memory_allocation   allocation;
    VkBuffer            buffer;
    uint64_t            bytes;
};

fnd_gfx_status fnd_gfx_create_staging(fnd_gfx_staging** out, fnd_gfx_hardware* hardware, const fnd_gfx_staging_create_info* info) {
    if (!out)                                   return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!hardware || !info || !info->bytes)     return fnd_gfx_status_err_invalid_argument;
    if (info->bytes > hardware->max_buffer_bytes) return fnd_gfx_status_err_unsupported;

    fnd_gfx_staging* staging = malloc(sizeof(fnd_gfx_staging));
    if (!staging) return fnd_gfx_status_err_out_of_host_memory;
    *staging = (fnd_gfx_staging){.hardware = hardware, .bytes = info->bytes};

    fnd_gfx_status status = create_buffer_memory(
        hardware, info->bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
        &staging->buffer, &staging->allocation
    );
    if (status) { fnd_gfx_free_staging(staging); return status; }

    *out = staging;
    return fnd_gfx_status_ok;
}

void fnd_gfx_free_staging(fnd_gfx_staging* staging) {
    if (!staging) return;
    vkDestroyBuffer(staging->hardware->device, staging->buffer, NULL);
    hardware_release_memory(staging->hardware, &staging->allocation);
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

fnd_gfx_status fnd_gfx_create_buffer(fnd_gfx_buffer** out, fnd_gfx_hardware* hardware, const fnd_gfx_buffer_create_info* info) {
    const fnd_gfx_buffer_usage known = fnd_gfx_buffer_usage_uniform | fnd_gfx_buffer_usage_storage
                                     | fnd_gfx_buffer_usage_copy_source | fnd_gfx_buffer_usage_copy_target;
    if (!out)                                                       return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!hardware || !info)                                         return fnd_gfx_status_err_invalid_argument;
    if (!info->bytes || !info->usage || (info->usage & ~known))     return fnd_gfx_status_err_invalid_argument;
    if (info->bytes > hardware->max_buffer_bytes)                   return fnd_gfx_status_err_unsupported;

    fnd_gfx_buffer* buffer = malloc(sizeof(fnd_gfx_buffer));
    if (!buffer) return fnd_gfx_status_err_out_of_host_memory;
    *buffer = (fnd_gfx_buffer){.hardware = hardware, .bytes = info->bytes, .usage = info->usage};

    fnd_gfx_buffer_usage u     = info->usage;
    VkBufferUsageFlags   usage = (u & fnd_gfx_buffer_usage_uniform     ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : 0)
                               | (u & fnd_gfx_buffer_usage_storage     ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0)
                               | (u & fnd_gfx_buffer_usage_copy_source ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT   : 0)
                               | (u & fnd_gfx_buffer_usage_copy_target ? VK_BUFFER_USAGE_TRANSFER_DST_BIT   : 0);
    fnd_gfx_status status = create_buffer_memory(
        hardware, info->bytes, usage, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &buffer->buffer, &buffer->allocation);
    if (status) { fnd_gfx_free_buffer(buffer); return status; }

    *out = buffer;
    return fnd_gfx_status_ok;
}

void fnd_gfx_free_buffer(fnd_gfx_buffer* buffer) {
    if (!buffer) return;
    hardware_unbind(buffer->hardware, &buffer->bind_cache);
    vkDestroyBuffer(buffer->hardware->device, buffer->buffer, NULL);
    hardware_release_memory(buffer->hardware, &buffer->allocation);
    free(buffer);
}

uint64_t fnd_gfx_buffer_query_bytes(fnd_gfx_buffer* buffer) {
    return buffer->bytes;
}

fnd_gfx_status fnd_gfx_buffer_bind(fnd_gfx_buffer* buffer, fnd_gfx_resource_type type, uint32_t* out_index) {
    if (!out_index) return fnd_gfx_status_err_invalid_argument;
    *out_index = FND_GFX_INVALID_INDEX;

    const VkPhysicalDeviceLimits* limits = &buffer->hardware->limits;
    switch (type) {
    case fnd_gfx_resource_type_uniform_buffer:
        if (!(buffer->usage & fnd_gfx_buffer_usage_uniform))    return fnd_gfx_status_err_invalid_argument;
        if (buffer->bytes > limits->maxUniformBufferRange)      return fnd_gfx_status_err_unsupported;
        break;
    case fnd_gfx_resource_type_storage_buffer:
        if (!(buffer->usage & fnd_gfx_buffer_usage_storage))    return fnd_gfx_status_err_invalid_argument;
        if (buffer->bytes > limits->maxStorageBufferRange)      return fnd_gfx_status_err_unsupported;
        break;
    default: return fnd_gfx_status_err_invalid_argument;
    }

    VkDescriptorBufferInfo buffer_info = {.buffer = buffer->buffer, .offset = 0, .range = VK_WHOLE_SIZE};
    return hardware_bind(buffer->hardware, &buffer->bind_cache, type, &buffer_info, NULL, out_index);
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

static uint32_t mip_chain_length(fnd_gfx_texture_dimensions d) {
    uint32_t largest = max_u32(d.width, max_u32(d.height, d.depth)), levels = 1;
    while (largest >>= 1) levels++;
    return levels;
}

static int texture_info_valid(const fnd_gfx_texture_create_info* info) {
    const fnd_gfx_texture_usage known = fnd_gfx_texture_usage_sampled | fnd_gfx_texture_usage_storage
        | fnd_gfx_texture_usage_color_attachment | fnd_gfx_texture_usage_depth_stencil_attachment
        | fnd_gfx_texture_usage_copy_source | fnd_gfx_texture_usage_copy_target;
    const fnd_gfx_texture_usage attachments = fnd_gfx_texture_usage_color_attachment | fnd_gfx_texture_usage_depth_stencil_attachment;
    fnd_gfx_texture_dimensions d = info->dimensions;
    int depth = (format_aspects(info->format) & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;

    if (info->usage == 0 || (info->usage & ~known))                                         return 0;
    if (info->format == fnd_gfx_texture_format_undefined || !TABLE_HAS(vk_formats, info->format)) return 0;
    if (!d.width || !d.height || !d.depth)                                                  return 0;
    if (!info->array_length || !info->mip_levels || info->mip_levels > mip_chain_length(d)) return 0;
    if (depth  && (info->usage & fnd_gfx_texture_usage_color_attachment))                   return 0;
    if (!depth && (info->usage & fnd_gfx_texture_usage_depth_stencil_attachment))           return 0;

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

static VkResult create_view(VkDevice device, VkImage image, VkImageViewType type, VkFormat format, VkImageSubresourceRange range, VkImageView* out) {
    VkImageView view   = VK_NULL_HANDLE;
    VkResult    result = vkCreateImageView(device, &(VkImageViewCreateInfo){
        .sType              = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image              = image,
        .viewType           = type,
        .format             = format,
        .subresourceRange   = range,
    }, NULL, &view);
    *out = result == VK_SUCCESS ? view : VK_NULL_HANDLE;
    return result;
}

fnd_gfx_status fnd_gfx_create_texture(fnd_gfx_texture** out, fnd_gfx_hardware* hardware, const fnd_gfx_texture_create_info* info) {
    if (!out)                       return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!hardware || !info)         return fnd_gfx_status_err_invalid_argument;
    if (!texture_info_valid(info))  return fnd_gfx_status_err_invalid_argument;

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
    if (cube && info->array_length > 6 && !hardware->feature_cube_array) return fnd_gfx_status_err_unsupported;
    VkImageFormatProperties support;
    VkResult result = vkGetPhysicalDeviceImageFormatProperties(
        hardware->physical_device, format, image_type, VK_IMAGE_TILING_OPTIMAL, usage, flags, &support);
    if (result != VK_SUCCESS) return status_from_vk(result);
    if (info->mip_levels   > support.maxMipLevels
     || info->array_length > support.maxArrayLayers
     || info->dimensions.width  > support.maxExtent.width
     || info->dimensions.height > support.maxExtent.height
     || info->dimensions.depth  > support.maxExtent.depth) return fnd_gfx_status_err_unsupported;

    fnd_gfx_texture* texture = calloc(1, sizeof(fnd_gfx_texture));
    if (!texture) return fnd_gfx_status_err_out_of_host_memory;
    *texture = (fnd_gfx_texture){
        .hardware   = hardware,
        .dimensions = info->dimensions,
        .format     = info->format,
        .usage      = info->usage,
        .mip_levels = info->mip_levels,
        .layers     = info->array_length,
    };

    VkImage image = VK_NULL_HANDLE;
    fnd_gfx_status status = status_from_vk(vkCreateImage(hardware->device, &(VkImageCreateInfo){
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
    }, NULL, &image));
    if (status) goto _fail;
    texture->image = image;

    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(hardware->device, texture->image, &requirements);
    status = fnd_gfx_status_err_out_of_device_memory;
    if (!hardware_alloc_memory(hardware, requirements, memory_kind_optimal, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &texture->allocation)) goto _fail;
    if ((status = status_from_vk(vkBindImageMemory(hardware->device, texture->image, texture->allocation.pool->memory, texture->allocation.offset)))) goto _fail;

    if (u & (fnd_gfx_texture_usage_color_attachment | fnd_gfx_texture_usage_depth_stencil_attachment)) {
        VkImageViewType type = texture_view_type(cube ? fnd_gfx_texture_type_2d : info->type, info->array_length);
        status = status_from_vk(create_view(hardware->device, texture->image, type, format,
            (VkImageSubresourceRange){aspect, 0, 1, 0, info->array_length}, &texture->attachment_view));
        if (status) goto _fail;
    }

    if (u & (fnd_gfx_texture_usage_sampled | fnd_gfx_texture_usage_storage)) {
        VkImageAspectFlags shader_aspect = aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : aspect;
        status = status_from_vk(create_view(hardware->device, texture->image, texture_view_type(info->type, info->array_length), format,
            (VkImageSubresourceRange){shader_aspect, 0, info->mip_levels, 0, info->array_length}, &texture->shader_view));
        if (status) goto _fail;
    }

    *out = texture;
    return fnd_gfx_status_ok;

_fail: fnd_gfx_free_texture(texture); return status;
}

// Window images are owned by their window and ignored here
void fnd_gfx_free_texture(fnd_gfx_texture* texture) {
    if (!texture || texture->external) return;

    VkDevice device = texture->hardware->device;
    hardware_unbind(texture->hardware, &texture->bind_cache);
    vkDestroyImageView(device, texture->shader_view,     NULL);
    vkDestroyImageView(device, texture->attachment_view, NULL);
    vkDestroyImage    (device, texture->image,           NULL);
    hardware_release_memory(texture->hardware, &texture->allocation);
    free(texture);
}

fnd_gfx_texture_dimensions fnd_gfx_texture_query_dimensions(fnd_gfx_texture* texture) {
    return texture->dimensions;
}

fnd_gfx_texture_format fnd_gfx_texture_query_format(fnd_gfx_texture* texture) {
    return texture->format;
}

fnd_gfx_status fnd_gfx_texture_bind(fnd_gfx_texture* texture, fnd_gfx_resource_type type, uint32_t* out_index) {
    if (!out_index) return fnd_gfx_status_err_invalid_argument;
    *out_index = FND_GFX_INVALID_INDEX;

    VkImageLayout layout;
    switch (type) {
    case fnd_gfx_resource_type_sampled_texture:
        if (!(texture->usage & fnd_gfx_texture_usage_sampled)) return fnd_gfx_status_err_invalid_argument;
        layout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;     // fnd_gfx_use_shader_read
        break;
    case fnd_gfx_resource_type_storage_texture:
        if (!(texture->usage & fnd_gfx_texture_usage_storage)) return fnd_gfx_status_err_invalid_argument;
        layout = VK_IMAGE_LAYOUT_GENERAL;               // fnd_gfx_use_shader_read_write
        break;
    default: return fnd_gfx_status_err_invalid_argument;
    }

    VkDescriptorImageInfo image_info = {.imageView = texture->shader_view, .imageLayout = layout};
    return hardware_bind(texture->hardware, &texture->bind_cache, type, NULL, &image_info, out_index);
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

fnd_gfx_status fnd_gfx_create_sampler(fnd_gfx_sampler** out, fnd_gfx_hardware* hardware, const fnd_gfx_sampler_create_info* info) {
    if (!out)                                   return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!hardware || !info)                     return fnd_gfx_status_err_invalid_argument;
    if (!sampler_info_valid(hardware, info))    return fnd_gfx_status_err_invalid_argument;

    fnd_gfx_sampler* sampler = calloc(1, sizeof(fnd_gfx_sampler));
    if (!sampler) return fnd_gfx_status_err_out_of_host_memory;
    sampler->hardware = hardware;

    VkSampler handle = VK_NULL_HANDLE;
    VkResult  result = vkCreateSampler(hardware->device, &(VkSamplerCreateInfo){
        .sType                      = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter                  = vk_filters[info->mag_filter],
        .minFilter                  = vk_filters[info->min_filter],
        .mipmapMode                 = vk_mipmap_modes[info->mipmap_filter],
        .addressModeU               = vk_wrappings[info->x_coord_wrapping],
        .addressModeV               = vk_wrappings[info->y_coord_wrapping],
        .addressModeW               = vk_wrappings[info->z_coord_wrapping],
        .mipLodBias                 = info->mip_lod_bias,
        .maxAnisotropy              = 1.0f,
        .compareOp                  = VK_COMPARE_OP_ALWAYS,
        .minLod                     = info->min_lod,
        .maxLod                     = info->max_lod,
        .borderColor                = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .unnormalizedCoordinates    = info->unnormalized_coordinates ? VK_TRUE : VK_FALSE,
    }, NULL, &handle);
    if (result != VK_SUCCESS) { free(sampler); return status_from_vk(result); }
    sampler->sampler = handle;

    *out = sampler;
    return fnd_gfx_status_ok;
}

void fnd_gfx_free_sampler(fnd_gfx_sampler* sampler) {
    if (!sampler) return;
    hardware_unbind(sampler->hardware, &sampler->bind_cache);
    vkDestroySampler(sampler->hardware->device, sampler->sampler, NULL);
    free(sampler);
}

fnd_gfx_status fnd_gfx_sampler_bind(fnd_gfx_sampler* sampler, uint32_t* out_index) {
    if (!out_index) return fnd_gfx_status_err_invalid_argument;
    *out_index = FND_GFX_INVALID_INDEX;
    VkDescriptorImageInfo image_info = {.sampler = sampler->sampler};
    return hardware_bind(sampler->hardware, &sampler->bind_cache, fnd_gfx_resource_type_sampler, NULL, &image_info, out_index);
}

// ===========================
// Shader

struct fnd_gfx_shader {
    fnd_gfx_hardware*   hardware;
    VkShaderModule      module;
};

fnd_gfx_status fnd_gfx_create_shader(fnd_gfx_shader** out, fnd_gfx_hardware* hardware, const fnd_gfx_shader_create_info* info) {
    if (!out)                   return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!hardware || !info)     return fnd_gfx_status_err_invalid_argument;
    if (!info->code || info->bytes < 4 || info->bytes % 4 || info->code[0] != 0x07230203u) return fnd_gfx_status_err_invalid_argument; // SPIR-V magic

    fnd_gfx_shader* shader = calloc(1, sizeof(fnd_gfx_shader));
    if (!shader) return fnd_gfx_status_err_out_of_host_memory;
    shader->hardware = hardware;

    VkShaderModule module = VK_NULL_HANDLE;
    VkResult       result = vkCreateShaderModule(hardware->device, &(VkShaderModuleCreateInfo){
        .sType      = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize   = info->bytes,
        .pCode      = info->code,
    }, NULL, &module);
    if (result != VK_SUCCESS) { free(shader); return status_from_vk(result); }
    shader->module = module;

    *out = shader;
    return fnd_gfx_status_ok;
}

void fnd_gfx_free_shader(fnd_gfx_shader* shader) {
    if (!shader) return;
    vkDestroyShaderModule(shader->hardware->device, shader->module, NULL);
    free(shader);
}

// ===========================
// Pipeline

static int format_has_features(const fnd_gfx_hardware* hardware, fnd_gfx_texture_format format, VkFormatFeatureFlags features) {
    VkFormatProperties properties;
    vkGetPhysicalDeviceFormatProperties(hardware->physical_device, vk_formats[format], &properties);
    return (properties.optimalTilingFeatures & features) == features;
}

// Contract checks, every enum is table checked before use
static int graphics_pipeline_info_valid(const fnd_gfx_hardware* hardware, const fnd_gfx_graphics_pipeline_create_info* info) {
    const fnd_gfx_pipeline_attachment_state* attachments = &info->attachment_state;
    const fnd_gfx_pipeline_blend_state*      blend       = &info->blend_state;
    const fnd_gfx_pipeline_rasterizer_state* rasterizer  = &info->rasterizer_state;

    if (!info->shaders[fnd_gfx_shader_stage_vertex])                                        return 0;
    if (attachments->color_attachments_count > FND_GFX_MAX_COLOR_ATTACHMENTS)               return 0;
    if (attachments->color_attachments_count > hardware->limits.maxColorAttachments)        return 0;
    if (attachments->color_attachments_count && !attachments->color_attachments_formats)    return 0;

    if (!TABLE_HAS(vk_topologies,  info->input_assembler_state.topology))                   return 0;
    if (!TABLE_HAS(vk_cull_modes,  rasterizer->cull_mode))                                  return 0;
    if (!TABLE_HAS(vk_fill_modes,  rasterizer->fill_mode))                                  return 0;
    if (!TABLE_HAS(vk_compare_ops, info->depth_stencil_state.depth_compare_op))             return 0;
    if (!TABLE_HAS(vk_blend_ops,   blend->blend_op) || !TABLE_HAS(vk_blend_ops, blend->alpha_blend_op)) return 0;
    if (!TABLE_HAS(vk_blend_factors, blend->src_factor)       || !TABLE_HAS(vk_blend_factors, blend->dst_factor)
     || !TABLE_HAS(vk_blend_factors, blend->alpha_src_factor) || !TABLE_HAS(vk_blend_factors, blend->alpha_dst_factor)) return 0;

    for (uint32_t i = 0; i < attachments->color_attachments_count; i++) {
        fnd_gfx_texture_format format = attachments->color_attachments_formats[i];
        if (!TABLE_HAS(vk_formats, format))                                                 return 0;
        if (format && format_aspects(format) != VK_IMAGE_ASPECT_COLOR_BIT)                  return 0;
    }

    fnd_gfx_texture_format depth = attachments->depth_stencil_format;
    if (!TABLE_HAS(vk_formats, depth))                                                      return 0;
    return !depth || (format_aspects(depth) & VK_IMAGE_ASPECT_DEPTH_BIT);
}

// Hardware checks of a valid info: optional features, attachment formats render (and blend when enabled)
static int graphics_pipeline_supported(const fnd_gfx_hardware* hardware, const fnd_gfx_graphics_pipeline_create_info* info) {
    const fnd_gfx_pipeline_attachment_state* attachments = &info->attachment_state;
    if (info->rasterizer_state.fill_mode == fnd_gfx_fill_mode_wireframe && !hardware->feature_wireframe) return 0;
    if (info->rasterizer_state.depth_clamp_enable && !hardware->feature_depth_clamp)                    return 0;

    VkFormatFeatureFlags color_features = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
                                        | (info->blend_state.blend_enable ? VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT : 0);
    for (uint32_t i = 0; i < attachments->color_attachments_count; i++) {
        fnd_gfx_texture_format format = attachments->color_attachments_formats[i];
        if (format && !format_has_features(hardware, format, color_features)) return 0;
    }

    fnd_gfx_texture_format depth = attachments->depth_stencil_format;
    return !depth || format_has_features(hardware, depth, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
}

fnd_gfx_status fnd_gfx_create_graphics_pipeline(fnd_gfx_pipeline** out, fnd_gfx_hardware* hardware, const fnd_gfx_graphics_pipeline_create_info* info) {
    if (!out)                                           return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!hardware || !info)                             return fnd_gfx_status_err_invalid_argument;
    if (!graphics_pipeline_info_valid(hardware, info))  return fnd_gfx_status_err_invalid_argument;
    if (!graphics_pipeline_supported(hardware, info))   return fnd_gfx_status_err_unsupported;

    const fnd_gfx_pipeline_attachment_state* attachments = &info->attachment_state;
    const fnd_gfx_pipeline_blend_state*      blend       = &info->blend_state;
    fnd_gfx_texture_format                   depth       = attachments->depth_stencil_format;

    fnd_gfx_pipeline* pipeline = calloc(1, sizeof(fnd_gfx_pipeline));
    if (!pipeline) return fnd_gfx_status_err_out_of_host_memory;
    pipeline->hardware       = hardware;
    pipeline->bind_point     = VK_PIPELINE_BIND_POINT_GRAPHICS;
    pipeline->color_count    = attachments->color_attachments_count;
    pipeline->depth_format   = vk_formats[depth];
    pipeline->stencil_format = format_aspects(depth) & VK_IMAGE_ASPECT_STENCIL_BIT ? pipeline->depth_format : VK_FORMAT_UNDEFINED;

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
    VkPipelineColorBlendAttachmentState color_blends[FND_GFX_MAX_COLOR_ATTACHMENTS];
    for (uint32_t i = 0; i < attachments->color_attachments_count; i++) {
        pipeline->color_formats[i] = vk_formats[attachments->color_attachments_formats[i]];
        color_blends[i] = (VkPipelineColorBlendAttachmentState){
            .blendEnable            = blend->blend_enable ? VK_TRUE : VK_FALSE,
            .colorBlendOp           = vk_blend_ops[blend->blend_op],
            .srcColorBlendFactor    = vk_blend_factors[blend->src_factor],
            .dstColorBlendFactor    = vk_blend_factors[blend->dst_factor],
            .alphaBlendOp           = vk_blend_ops[blend->alpha_blend_op],
            .srcAlphaBlendFactor    = vk_blend_factors[blend->alpha_src_factor],
            .dstAlphaBlendFactor    = vk_blend_factors[blend->alpha_dst_factor],
            .colorWriteMask         = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
    }

    VkPipeline handle = VK_NULL_HANDLE;
    VkResult   result = vkCreateGraphicsPipelines(hardware->device, VK_NULL_HANDLE, 1, &(VkGraphicsPipelineCreateInfo){
        .sType                  = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext                  = &(VkPipelineRenderingCreateInfo){
            .sType                      = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount       = pipeline->color_count,
            .pColorAttachmentFormats    = pipeline->color_formats,
            .depthAttachmentFormat      = pipeline->depth_format,
            .stencilAttachmentFormat    = pipeline->stencil_format,
        },
        .stageCount             = stages_count,
        .pStages                = stages,
        .pVertexInputState      = &(VkPipelineVertexInputStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
        },
        .pInputAssemblyState    = &(VkPipelineInputAssemblyStateCreateInfo){
            .sType      = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology   = vk_topologies[info->input_assembler_state.topology],
        },
        .pViewportState         = &(VkPipelineViewportStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1
        },
        .pRasterizationState    = &(VkPipelineRasterizationStateCreateInfo){
            .sType              = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .depthClampEnable   = info->rasterizer_state.depth_clamp_enable ? VK_TRUE : VK_FALSE,
            .polygonMode        = vk_fill_modes[info->rasterizer_state.fill_mode],
            .cullMode           = vk_cull_modes[info->rasterizer_state.cull_mode],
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
            .depthCompareOp     = vk_compare_ops[info->depth_stencil_state.depth_compare_op],
        },
        .pColorBlendState       = &(VkPipelineColorBlendStateCreateInfo){
            .sType              = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount    = pipeline->color_count,
            .pAttachments       = color_blends,
        },
        .pDynamicState          = &(VkPipelineDynamicStateCreateInfo){
            .sType              = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount  = 2,
            .pDynamicStates     = (VkDynamicState[]){VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR},
        },
        .layout                 = hardware->pipeline_layout,
        .basePipelineIndex      = -1,
    }, NULL, &handle);
    if (result != VK_SUCCESS) { free(pipeline); return status_from_vk(result); }
    pipeline->pipeline = handle;

    *out = pipeline;
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_create_compute_pipeline(fnd_gfx_pipeline** out, fnd_gfx_hardware* hardware, const fnd_gfx_compute_pipeline_create_info* info) {
    if (!out)                               return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!hardware || !info || !info->shader) return fnd_gfx_status_err_invalid_argument;

    fnd_gfx_pipeline* pipeline = calloc(1, sizeof(fnd_gfx_pipeline));
    if (!pipeline) return fnd_gfx_status_err_out_of_host_memory;
    pipeline->hardware   = hardware;
    pipeline->bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;

    VkPipeline handle = VK_NULL_HANDLE;
    VkResult   result = vkCreateComputePipelines(hardware->device, VK_NULL_HANDLE, 1, &(VkComputePipelineCreateInfo){
        .sType  = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage  = {
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = info->shader->module,
            .pName  = "main",
        },
        .layout             = hardware->pipeline_layout,
        .basePipelineIndex  = -1,
    }, NULL, &handle);
    if (result != VK_SUCCESS) { free(pipeline); return status_from_vk(result); }
    pipeline->pipeline = handle;

    *out = pipeline;
    return fnd_gfx_status_ok;
}

void fnd_gfx_free_pipeline(fnd_gfx_pipeline* pipeline) {
    if (!pipeline) return;
    vkDestroyPipeline(pipeline->hardware->device, pipeline->pipeline, NULL);
    free(pipeline);
}

// ===========================
// Command Checks
// First failure is kept, later commands are skipped and return it.
// Outside the recorder callback the buffer is ended and may be pending, so nothing is recorded or kept.

static fnd_gfx_status cmd_fail(fnd_gfx_commands* commands, fnd_gfx_status status) {
    if (!commands->status) commands->status = status;
    return commands->status;
}

#define CMD_BEGIN(commands)                     do { if (!(commands)->recording) return fnd_gfx_status_err_invalid_state;    \
                                                     if ((commands)->status)     return (commands)->status; } while (0)
#define CMD_REQUIRE(commands, condition, error) do { if (!(condition)) return cmd_fail((commands), (error)); } while (0)
#define CMD_STATE(commands, condition)          CMD_REQUIRE(commands, condition, fnd_gfx_status_err_invalid_state)
#define CMD_ARGUMENT(commands, condition)       CMD_REQUIRE(commands, condition, fnd_gfx_status_err_invalid_argument)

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
    const VkPipelineStageFlags2 shaders = graphics ? VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT
                                        : domain == fnd_gfx_command_domain_compute ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : 0;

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

static int buffer_use_allowed(const fnd_gfx_buffer* buffer, fnd_gfx_use use) {
    switch (use) {
    case fnd_gfx_use_none:              return 1;
    case fnd_gfx_use_copy_source:       return (buffer->usage & fnd_gfx_buffer_usage_copy_source) != 0;
    case fnd_gfx_use_copy_target:       return (buffer->usage & fnd_gfx_buffer_usage_copy_target) != 0;
    case fnd_gfx_use_shader_read:       return (buffer->usage & (fnd_gfx_buffer_usage_uniform | fnd_gfx_buffer_usage_storage)) != 0;
    case fnd_gfx_use_shader_read_write: return (buffer->usage & fnd_gfx_buffer_usage_storage) != 0;
    default:                            return 0;
    }
}

static int texture_use_allowed(const fnd_gfx_texture* texture, fnd_gfx_use use) {
    switch (use) {
    case fnd_gfx_use_none:                      return 1;
    case fnd_gfx_use_copy_source:               return (texture->usage & fnd_gfx_texture_usage_copy_source) != 0;
    case fnd_gfx_use_copy_target:               return (texture->usage & fnd_gfx_texture_usage_copy_target) != 0;
    case fnd_gfx_use_shader_read:               return (texture->usage & fnd_gfx_texture_usage_sampled) != 0;
    case fnd_gfx_use_shader_read_write:         return (texture->usage & fnd_gfx_texture_usage_storage) != 0;
    case fnd_gfx_use_color_attachment:          return (texture->usage & fnd_gfx_texture_usage_color_attachment) != 0;
    case fnd_gfx_use_depth_stencil_attachment:  return (texture->usage & fnd_gfx_texture_usage_depth_stencil_attachment) != 0;
    case fnd_gfx_use_present:                   return texture->external;
    default:                                    return 0;
    }
}

fnd_gfx_status fnd_gfx_cmd_use_buffer(fnd_gfx_commands* commands, fnd_gfx_buffer* buffer, fnd_gfx_use before, fnd_gfx_use after) {
    CMD_BEGIN(commands);
    CMD_STATE   (commands, !commands->rendering);
    CMD_ARGUMENT(commands, after != fnd_gfx_use_none && buffer_use_allowed(buffer, before) && buffer_use_allowed(buffer, after));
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
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_cmd_use_texture(fnd_gfx_commands* commands, fnd_gfx_texture* texture, fnd_gfx_use before, fnd_gfx_use after) {
    CMD_BEGIN(commands);
    CMD_STATE   (commands, !commands->rendering);
    CMD_ARGUMENT(commands, after != fnd_gfx_use_none && texture_use_allowed(texture, before) && texture_use_allowed(texture, after));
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
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_cmd_write_constants(fnd_gfx_commands* commands, uint32_t offset, uint32_t bytes, const void* data) {
    CMD_BEGIN(commands);
    CMD_STATE   (commands, commands->domain != fnd_gfx_command_domain_transfer);
    CMD_ARGUMENT(commands, data && bytes && offset % 4 == 0 && bytes % 4 == 0 && range_fits(offset, bytes, FND_GFX_MAX_CONSTANTS_BYTES));
    vkCmdPushConstants(commands->buffer, commands->hardware->pipeline_layout, VK_SHADER_STAGE_ALL, offset, bytes, data);
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_cmd_bind_pipeline(fnd_gfx_commands* commands, fnd_gfx_pipeline* pipeline) {
    CMD_BEGIN(commands);
    int graphics = pipeline->bind_point == VK_PIPELINE_BIND_POINT_GRAPHICS;
    CMD_STATE(commands, graphics ? commands->domain == fnd_gfx_command_domain_graphics : commands->domain != fnd_gfx_command_domain_transfer);

    vkCmdBindPipeline(commands->buffer, pipeline->bind_point, pipeline->pipeline);
    if (graphics) commands->graphics_pipeline = pipeline;
    else          commands->compute_pipeline  = pipeline;
    return fnd_gfx_status_ok;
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

// Spec: region inside the mip, offsets and sizes in queue granularity (zero: whole mip) unless reaching the mip edge,
// staging range inside staging, staging offset aligned to texel (4 for depth and transfer only families)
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
        if (!size[i] || !range_fits(offset[i], size[i], extent[i]))                 return 0;
        int edge = offset[i] + size[i] == extent[i];                                // Cannot overflow, checked above
        if (!grain[i] && (offset[i] || !edge))                                      return 0;
        if (grain[i] && (offset[i] % grain[i] || (size[i] % grain[i] && !edge)))    return 0;
    }

    // Both are powers of two, so the larger one is their least common multiple
    uint64_t texel = fnd_gfx_texture_format_get_pixel_bytes(texture->format);
    uint64_t align = format_aspects(texture->format) & VK_IMAGE_ASPECT_DEPTH_BIT ? 4 : texel;
    if (align < commands->hardware->copy_align[commands->domain]) align = commands->hardware->copy_align[commands->domain];
    uint64_t bytes = (uint64_t)size[0] * size[1] * size[2] * texel;   // Cannot overflow, sizes are within hardware image extents
    return staging_offset % align == 0 && range_fits(staging_offset, bytes, staging->bytes);
}

static VkBufferImageCopy texture_region_to_vk(const fnd_gfx_texture* texture, uint64_t buffer_offset, fnd_gfx_texture_region region) {
    return (VkBufferImageCopy){
        .bufferOffset       = buffer_offset,
        .imageSubresource   = {format_aspects(texture->format) & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                               region.mip_level, region.array_layer, 1},
        .imageOffset        = {(int32_t)region.offset.width, (int32_t)region.offset.height, (int32_t)region.offset.depth},
        .imageExtent        = {region.size.width, region.size.height, region.size.depth},
    };
}

fnd_gfx_status fnd_gfx_tcmd_copy_staging_to_buffer(
    fnd_gfx_commands* commands, fnd_gfx_staging* source, fnd_gfx_buffer* target,
    uint64_t source_offset, uint64_t target_offset, uint64_t bytes
) {
    CMD_BEGIN(commands);
    CMD_STATE   (commands, !commands->rendering);
    CMD_ARGUMENT(commands, target->usage & fnd_gfx_buffer_usage_copy_target);
    CMD_ARGUMENT(commands, bytes && range_fits(source_offset, bytes, source->bytes) && range_fits(target_offset, bytes, target->bytes));
    vkCmdCopyBuffer(commands->buffer, source->buffer, target->buffer, 1, &(VkBufferCopy){source_offset, target_offset, bytes});
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_tcmd_copy_buffer_to_staging(
    fnd_gfx_commands* commands, fnd_gfx_buffer* source, fnd_gfx_staging* target,
    uint64_t source_offset, uint64_t target_offset, uint64_t bytes
) {
    CMD_BEGIN(commands);
    CMD_STATE   (commands, !commands->rendering);
    CMD_ARGUMENT(commands, source->usage & fnd_gfx_buffer_usage_copy_source);
    CMD_ARGUMENT(commands, bytes && range_fits(source_offset, bytes, source->bytes) && range_fits(target_offset, bytes, target->bytes));
    staging_write_barrier(commands, 0);
    vkCmdCopyBuffer(commands->buffer, source->buffer, target->buffer, 1, &(VkBufferCopy){source_offset, target_offset, bytes});
    staging_write_barrier(commands, 1);
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_tcmd_copy_buffer_to_buffer(
    fnd_gfx_commands* commands, fnd_gfx_buffer* source, fnd_gfx_buffer* target,
    uint64_t source_offset, uint64_t target_offset, uint64_t bytes
) {
    CMD_BEGIN(commands);
    CMD_STATE   (commands, !commands->rendering);
    CMD_ARGUMENT(commands, (source->usage & fnd_gfx_buffer_usage_copy_source) && (target->usage & fnd_gfx_buffer_usage_copy_target));
    CMD_ARGUMENT(commands, bytes && range_fits(source_offset, bytes, source->bytes) && range_fits(target_offset, bytes, target->bytes));
    CMD_ARGUMENT(commands, source != target || source_offset + bytes <= target_offset || target_offset + bytes <= source_offset);
    vkCmdCopyBuffer(commands->buffer, source->buffer, target->buffer, 1, &(VkBufferCopy){source_offset, target_offset, bytes});
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_tcmd_copy_staging_to_texture(
    fnd_gfx_commands* commands, fnd_gfx_staging* source, fnd_gfx_texture* target,
    uint64_t source_offset, fnd_gfx_texture_region target_region
) {
    CMD_BEGIN(commands);
    CMD_STATE   (commands, !commands->rendering);
    CMD_ARGUMENT(commands, target->usage & fnd_gfx_texture_usage_copy_target);
    CMD_STATE   (commands, commands->domain == fnd_gfx_command_domain_graphics || format_aspects(target->format) == VK_IMAGE_ASPECT_COLOR_BIT);
    CMD_ARGUMENT(commands, texture_copy_valid(commands, target, source, source_offset, target_region));
    VkBufferImageCopy region = texture_region_to_vk(target, source_offset, target_region);
    vkCmdCopyBufferToImage(commands->buffer, source->buffer, target->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_tcmd_copy_texture_to_staging(
    fnd_gfx_commands* commands, fnd_gfx_texture* source, fnd_gfx_staging* target,
    fnd_gfx_texture_region source_region, uint64_t target_offset
) {
    CMD_BEGIN(commands);
    CMD_STATE   (commands, !commands->rendering);
    CMD_ARGUMENT(commands, source->usage & fnd_gfx_texture_usage_copy_source);
    CMD_ARGUMENT(commands, texture_copy_valid(commands, source, target, target_offset, source_region));
    VkBufferImageCopy region = texture_region_to_vk(source, target_offset, source_region);
    staging_write_barrier(commands, 0);
    vkCmdCopyImageToBuffer(commands->buffer, source->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target->buffer, 1, &region);
    staging_write_barrier(commands, 1);
    return fnd_gfx_status_ok;
}

// ===========================
// Compute Commands

fnd_gfx_status fnd_gfx_ccmd_dispatch(fnd_gfx_commands* commands, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z) {
    const uint32_t* max = commands->hardware->limits.maxComputeWorkGroupCount;
    CMD_BEGIN(commands);
    CMD_STATE   (commands, commands->domain != fnd_gfx_command_domain_transfer && !commands->rendering && commands->compute_pipeline);
    CMD_ARGUMENT(commands, groups_x <= max[0] && groups_y <= max[1] && groups_z <= max[2]);
    vkCmdDispatch(commands->buffer, groups_x, groups_y, groups_z);
    return fnd_gfx_status_ok;
}

// ===========================
// Graphics Commands

// Attachment checks: usage, aspect and rendering area inside the texture
static int rendering_attachment_valid(const fnd_gfx_gcmd_rendering_attachment_info* attachment, const fnd_gfx_gcmd_rendering_info* info, int depth) {
    const fnd_gfx_texture* texture = attachment->texture;
    fnd_gfx_texture_usage  usage   = depth ? fnd_gfx_texture_usage_depth_stencil_attachment : fnd_gfx_texture_usage_color_attachment;

    if (!TABLE_HAS(vk_load_ops, attachment->load_op) || !TABLE_HAS(vk_store_ops, attachment->store_op)) return 0;
    return (texture->usage & usage)
        && range_fits(info->area_offset_x, info->area_width,  texture->dimensions.width)
        && range_fits(info->area_offset_y, info->area_height, texture->dimensions.height);
}

static VkRenderingAttachmentInfo rendering_attachment_to_vk(const fnd_gfx_gcmd_rendering_attachment_info* info, int depth) {
    VkRenderingAttachmentInfo attachment = {
        .sType          = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView      = info->texture->attachment_view,
        .imageLayout    = VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
        .loadOp         = vk_load_ops [info->load_op],
        .storeOp        = vk_store_ops[info->store_op],
    };
    if (depth) attachment.clearValue.depthStencil = (VkClearDepthStencilValue){info->clear_depth, info->clear_stencil};
    else       attachment.clearValue.color = (VkClearColorValue){{info->clear_color.r, info->clear_color.g, info->clear_color.b, info->clear_color.a}};
    return attachment;
}

fnd_gfx_status fnd_gfx_gcmd_begin_rendering(fnd_gfx_commands* commands, const fnd_gfx_gcmd_rendering_info* info) {
    const fnd_gfx_gcmd_rendering_attachment_info* depth_info = info ? info->depth_stencil_attachment : NULL;
    CMD_BEGIN(commands);
    CMD_STATE   (commands, commands->domain == fnd_gfx_command_domain_graphics && !commands->rendering);
    CMD_ARGUMENT(commands, info && info->area_width && info->area_height);
    CMD_ARGUMENT(commands, info->area_offset_x <= INT32_MAX && info->area_offset_y <= INT32_MAX);
    CMD_ARGUMENT(commands, info->color_attachments_count <= FND_GFX_MAX_COLOR_ATTACHMENTS);
    CMD_ARGUMENT(commands, info->color_attachments_count <= commands->hardware->limits.maxColorAttachments);
    CMD_ARGUMENT(commands, !info->color_attachments_count || info->color_attachments);
    CMD_ARGUMENT(commands, !depth_info || (depth_info->texture && rendering_attachment_valid(depth_info, info, 1)));

    // Unused color attachments render nothing, their format is undefined
    VkRenderingAttachmentInfo colors[FND_GFX_MAX_COLOR_ATTACHMENTS];
    for (uint32_t i = 0; i < info->color_attachments_count; i++) {
        const fnd_gfx_gcmd_rendering_attachment_info* color = &info->color_attachments[i];
        if (!color->texture) {
            colors[i] = (VkRenderingAttachmentInfo){.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            commands->color_formats[i] = VK_FORMAT_UNDEFINED;
            continue;
        }
        CMD_ARGUMENT(commands, rendering_attachment_valid(color, info, 0));
        colors[i] = rendering_attachment_to_vk(color, 0);
        commands->color_formats[i] = vk_formats[color->texture->format];
    }

    VkRenderingAttachmentInfo depth   = {0};
    VkImageAspectFlags        aspects = 0;
    if (depth_info) {
        depth   = rendering_attachment_to_vk(depth_info, 1);
        aspects = format_aspects(depth_info->texture->format);
    }

    commands->rendering      = 1;
    commands->color_count    = info->color_attachments_count;
    commands->depth_format   = aspects & VK_IMAGE_ASPECT_DEPTH_BIT   ? vk_formats[depth_info->texture->format] : VK_FORMAT_UNDEFINED;
    commands->stencil_format = aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? vk_formats[depth_info->texture->format] : VK_FORMAT_UNDEFINED;

    vkCmdBeginRendering(commands->buffer, &(VkRenderingInfo){
        .sType                  = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea             = {{(int32_t)info->area_offset_x, (int32_t)info->area_offset_y}, {info->area_width, info->area_height}},
        .layerCount             = 1,
        .colorAttachmentCount   = info->color_attachments_count,
        .pColorAttachments      = colors,
        .pDepthAttachment       = aspects & VK_IMAGE_ASPECT_DEPTH_BIT   ? &depth : NULL,
        .pStencilAttachment     = aspects & VK_IMAGE_ASPECT_STENCIL_BIT ? &depth : NULL,
    });
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_gcmd_finish_rendering(fnd_gfx_commands* commands) {
    CMD_BEGIN(commands);
    CMD_STATE(commands, commands->rendering);
    vkCmdEndRendering(commands->buffer);
    commands->rendering = 0;
    return fnd_gfx_status_ok;
}

// Spec: bound pipeline attachment formats equal the rendering ones, unused attachments are undefined in both
static int pipeline_matches_rendering(const fnd_gfx_commands* commands, const fnd_gfx_pipeline* pipeline) {
    if (pipeline->color_count    != commands->color_count)    return 0;
    if (pipeline->depth_format   != commands->depth_format)   return 0;
    if (pipeline->stencil_format != commands->stencil_format) return 0;
    for (uint32_t i = 0; i < pipeline->color_count; i++) if (pipeline->color_formats[i] != commands->color_formats[i]) return 0;
    return 1;
}

fnd_gfx_status fnd_gfx_gcmd_draw(
    fnd_gfx_commands* commands,
    uint32_t vertices_base, uint32_t vertices_count,
    uint32_t instances_base, uint32_t instances_count
) {
    CMD_BEGIN(commands);
    CMD_STATE(commands, commands->rendering && commands->graphics_pipeline && commands->viewport_set && commands->scissors_set);
    CMD_STATE(commands, pipeline_matches_rendering(commands, commands->graphics_pipeline));
    vkCmdDraw(commands->buffer, vertices_count, instances_count, vertices_base, instances_base);
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_gcmd_set_scissors(fnd_gfx_commands* commands, uint32_t root_x, uint32_t root_y, uint32_t width, uint32_t height) {
    CMD_BEGIN(commands);
    CMD_STATE   (commands, commands->domain == fnd_gfx_command_domain_graphics);
    CMD_ARGUMENT(commands, range_fits(root_x, width, INT32_MAX) && range_fits(root_y, height, INT32_MAX));
    vkCmdSetScissor(commands->buffer, 0, 1, &(VkRect2D){{(int32_t)root_x, (int32_t)root_y}, {width, height}});
    commands->scissors_set = 1;
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_gcmd_set_viewport(fnd_gfx_commands* commands, int32_t root_x, int32_t root_y, uint32_t width, uint32_t height) {
    const VkPhysicalDeviceLimits* limits = &commands->hardware->limits;
    CMD_BEGIN(commands);
    CMD_STATE   (commands, commands->domain == fnd_gfx_command_domain_graphics);
    CMD_ARGUMENT(commands, width && height && width <= limits->maxViewportDimensions[0] && height <= limits->maxViewportDimensions[1]);
    CMD_ARGUMENT(commands, (float)root_x >= limits->viewportBoundsRange[0] && (float)root_x + (float)width  <= limits->viewportBoundsRange[1]);
    CMD_ARGUMENT(commands, (float)root_y >= limits->viewportBoundsRange[0] && (float)root_y + (float)height <= limits->viewportBoundsRange[1]);
    vkCmdSetViewport(commands->buffer, 0, 1, &(VkViewport){(float)root_x, (float)root_y, (float)width, (float)height, 0.0f, 1.0f});
    commands->viewport_set = 1;
    return fnd_gfx_status_ok;
}

#undef CMD_BEGIN
#undef CMD_REQUIRE
#undef CMD_STATE
#undef CMD_ARGUMENT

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
    float               scroll_pending;     // accumulated by any event poll
    float               scroll;             // moved from pending at acquire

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
    uint32_t            held_index;         // acquired, but the submit waiting its semaphore failed; retried first
};

static void window_scroll_callback(GLFWwindow* platform_window, double xoffset, double yoffset) {
    (void)xoffset;
    fnd_gfx_window* window = glfwGetWindowUserPointer(platform_window);
    window->scroll_pending += (float)yoffset;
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

// ok when ready, err_not_ready when nothing can be presented (zero size)
static fnd_gfx_status window_rebuild(fnd_gfx_window* window) {
    fnd_gfx_hardware* hardware = window->hardware;
    VkDevice          device   = hardware->device;

    // Rebuilds are rare, idle hardware makes retiring the old swapchain trivially safe
    fnd_gfx_status status = fnd_gfx_hardware_wait_idle(hardware);
    if (status) return status;
    window_release_images(window);

    VkSurfaceCapabilitiesKHR caps;
    if ((status = status_from_vk(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(hardware->physical_device, window->surface, &caps)))) return status;

    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        int fw, fh; glfwGetFramebufferSize(window->window, &fw, &fh);
        extent.width  = max_u32(caps.minImageExtent.width,  min_u32((uint32_t)(fw > 0 ? fw : 0), caps.maxImageExtent.width));
        extent.height = max_u32(caps.minImageExtent.height, min_u32((uint32_t)(fh > 0 ? fh : 0), caps.maxImageExtent.height));
    }

    VkSwapchainKHR old = window->swapchain;
    window->swapchain  = VK_NULL_HANDLE;

    if (extent.width == 0 || extent.height == 0) {
        vkDestroySwapchainKHR(device, old, NULL);
        return fnd_gfx_status_err_not_ready;   // minimized, retried on next acquire
    }

    if (caps.minImageCount > WINDOW_MAX_IMAGES) {
        vkDestroySwapchainKHR(device, old, NULL);
        return fnd_gfx_status_err_unsupported;
    }
    uint32_t images = max_u32(window->desired_images, caps.minImageCount);
    if (caps.maxImageCount) images = min_u32(images, caps.maxImageCount);
    images = min_u32(images, WINDOW_MAX_IMAGES);

    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    while (!(caps.supportedCompositeAlpha & alpha) && alpha < VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) alpha = (VkCompositeAlphaFlagBitsKHR)(alpha << 1);

    uint32_t families[2] = {hardware->domain_family[fnd_gfx_command_domain_graphics], hardware->present_family};
    int      concurrent  = families[0] != families[1];

    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkResult       result    = vkCreateSwapchainKHR(device, &(VkSwapchainCreateInfoKHR){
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
    }, NULL, &swapchain);
    vkDestroySwapchainKHR(device, old, NULL);
    if (result != VK_SUCCESS) return status_from_vk(result);
    window->swapchain = swapchain;

    VkImage  swapchain_images[WINDOW_MAX_IMAGES];
    uint32_t count = WINDOW_MAX_IMAGES;
    // Driver may create more images than requested, every acquirable index must fit images[]
    result = vkGetSwapchainImagesKHR(device, window->swapchain, &count, swapchain_images);
    status = result == VK_INCOMPLETE ? fnd_gfx_status_err_unsupported : status_from_vk(result);
    if (status) goto _fail;

    for (uint32_t i = 0; i < count; i++) {
        VkImageView view;
        status = status_from_vk(create_view(device, swapchain_images[i], VK_IMAGE_VIEW_TYPE_2D, window->surface_format.format,
            (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, &view));
        if (status) goto _fail;

        VkSemaphore semaphore = VK_NULL_HANDLE;
        status = status_from_vk(create_semaphore(device, 0, 0, &semaphore));
        if (status) { vkDestroyImageView(device, view, NULL); goto _fail; }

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
        window->present_semaphores[i] = semaphore;
        window->image_count           = i + 1;
    }

    window->width         = extent.width;
    window->height        = extent.height;
    window->needs_rebuild = 0;
    return fnd_gfx_status_ok;

_fail:
    window_release_images(window);
    vkDestroySwapchainKHR(device, window->swapchain, NULL);
    window->swapchain = VK_NULL_HANDLE;
    return status;
}

static int window_pick_surface(fnd_gfx_window* window, int disable_vsync) {
    VkPhysicalDevice device = window->hardware->physical_device;

    // Format: sRGB color space only (others are HDR / wide gamut), prefer bgra8 srgb, else first expressible format
    VkSurfaceFormatKHR formats[WINDOW_MAX_SURFACE_FORMATS]; uint32_t formats_count = WINDOW_MAX_SURFACE_FORMATS;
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

    // Presentation: fifo is vsync and always supported; without vsync prefer mailbox, which never tears
    window->present_mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!disable_vsync) return 1;

    VkPresentModeKHR modes[WINDOW_MAX_PRESENT_MODES]; uint32_t modes_count = WINDOW_MAX_PRESENT_MODES;
    result = vkGetPhysicalDeviceSurfacePresentModesKHR(device, window->surface, &modes_count, modes);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE) return 0;
    for (uint32_t i = 0; i < modes_count; i++) if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) window->present_mode = modes[i];
    return 1;
}

fnd_gfx_status fnd_gfx_create_window(fnd_gfx_window** out, fnd_gfx_hardware* hardware, const fnd_gfx_window_create_info* info) {
    if (!out)                                                       return fnd_gfx_status_err_invalid_argument;
    *out = NULL;
    if (!hardware || !info || !info->title)                         return fnd_gfx_status_err_invalid_argument;
    if (!info->width  || info->width  > INT32_MAX)                  return fnd_gfx_status_err_invalid_argument;
    if (!info->height || info->height > INT32_MAX)                  return fnd_gfx_status_err_invalid_argument;
    if (!hardware->present_queue)                                   return fnd_gfx_status_err_invalid_state;
    if (hardware->domain_family[fnd_gfx_command_domain_graphics] == UINT32_MAX) return fnd_gfx_status_err_invalid_state;

    fnd_gfx_window* window = calloc(1, sizeof(fnd_gfx_window));
    if (!window) return fnd_gfx_status_err_out_of_host_memory;
    window->hardware       = hardware;
    window->desired_images = info->image_count;
    window->needs_rebuild  = 1;
    window->held_index     = FND_GFX_INVALID_INDEX;

    fnd_gfx_status status = fnd_gfx_status_err_platform;
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE,    GLFW_TRUE);
    window->window = glfwCreateWindow((int)info->width, (int)info->height, info->title, NULL, NULL);
    if (!window->window) goto _fail;

    glfwSetWindowUserPointer        (window->window, window);
    glfwSetScrollCallback           (window->window, window_scroll_callback);
    glfwSetFramebufferSizeCallback  (window->window, window_framebuffer_callback);

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if ((status = status_from_vk(glfwCreateWindowSurface(hardware->library->instance, window->window, NULL, &surface)))) goto _fail;
    window->surface = surface;

    VkBool32 supported = VK_FALSE;
    if ((status = status_from_vk(vkGetPhysicalDeviceSurfaceSupportKHR(hardware->physical_device, hardware->present_family, window->surface, &supported)))) goto _fail;
    status = fnd_gfx_status_err_unsupported;
    if (!supported || !window_pick_surface(window, info->disable_vsync)) goto _fail;

    // Acquire synchronization
    if ((status = status_from_vk(create_semaphore(hardware->device, 1, 0, &window->acquire_timeline)))) goto _fail;
    for (uint32_t i = 0; i < WINDOW_ACQUIRE_SLOTS; i++) {
        if ((status = status_from_vk(create_semaphore(hardware->device, 0, 0, &window->acquire_semaphores[i])))) goto _fail;
    }

    // Minimized at creation is fine, acquire rebuilds once restored
    status = window_rebuild(window);
    if (status && status != fnd_gfx_status_err_not_ready) goto _fail;

    *out = window;
    return fnd_gfx_status_ok;

_fail: fnd_gfx_free_window(window); return status;
}

void fnd_gfx_free_window(fnd_gfx_window* window) {
    if (!window) return;
    fnd_gfx_hardware* hardware = window->hardware;

    // A held acquire still has a pending semaphore signal, consume it so the semaphore can be destroyed
    if (window->held_index != FND_GFX_INVALID_INDEX) {
        queue_submit(hardware->present_queue, &(VkSubmitInfo2){
            .sType                  = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
            .waitSemaphoreInfoCount = 1,
            .pWaitSemaphoreInfos    = &(VkSemaphoreSubmitInfo){
                .sType      = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .semaphore  = window->acquire_semaphores[window->acquire_count % WINDOW_ACQUIRE_SLOTS],
                .stageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            },
        });
    }

    fnd_gfx_hardware_wait_idle(hardware);
    window_release_images(window);
    vkDestroySwapchainKHR(hardware->device, window->swapchain, NULL);
    for (uint32_t i = 0; i < WINDOW_ACQUIRE_SLOTS; i++) vkDestroySemaphore(hardware->device, window->acquire_semaphores[i], NULL);
    vkDestroySemaphore(hardware->device, window->acquire_timeline, NULL);
    vkDestroySurfaceKHR(hardware->library->instance, window->surface, NULL);
    if (window->window) glfwDestroyWindow(window->window);
    free(window);
}

fnd_gfx_status fnd_gfx_window_acquire(fnd_gfx_window* window, fnd_gfx_timeline* signal_timeline, uint64_t signal_value, uint32_t* out_index) {
    if (!out_index)                 return fnd_gfx_status_err_invalid_argument;
    *out_index = FND_GFX_INVALID_INDEX;
    if (!window || !signal_timeline) return fnd_gfx_status_err_invalid_argument;
    fnd_gfx_hardware* hardware = window->hardware;

    // Scroll of this frame, events polled for other windows count too
    glfwPollEvents();
    window->scroll         = window->scroll_pending;
    window->scroll_pending = 0.0f;

    // A previous acquire got an image but failed to submit the wait on its semaphore (failed submits leave
    // semaphores untouched), so the slot semaphore is still pending: retry that submit with the same image
    uint32_t slot  = (uint32_t)(window->acquire_count % WINDOW_ACQUIRE_SLOTS);
    uint32_t index = window->held_index;
    if (index == FND_GFX_INVALID_INDEX) {
        if (window->needs_rebuild || !window->swapchain) {
            // Minimized, nothing to present; skip the rebuild and its idle wait until restored
            int fw, fh; glfwGetFramebufferSize(window->window, &fw, &fh);
            if (fw <= 0 || fh <= 0) { window->width = window->height = 0; return fnd_gfx_status_err_not_ready; }
            fnd_gfx_status status = window_rebuild(window);
            if (status) return status;
        }

        // Slot semaphore is free once the submit that waited it executed
        fnd_gfx_status status = status_from_vk(vkWaitSemaphores(hardware->device, &(VkSemaphoreWaitInfo){
            .sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
            .semaphoreCount = 1,
            .pSemaphores    = &window->acquire_timeline,
            .pValues        = &window->acquire_values[slot],
        }, UINT64_MAX));
        if (status) return status;

        VkResult result = vkAcquireNextImageKHR(hardware->device, window->swapchain, UINT64_MAX, window->acquire_semaphores[slot], VK_NULL_HANDLE, &index);
        if (result == VK_SUBOPTIMAL_KHR)    window->needs_rebuild = 1;     // image acquired, rebuild next frame
        else if (result != VK_SUCCESS) {
            if (result == VK_ERROR_OUT_OF_DATE_KHR) window->needs_rebuild = 1;
            return status_from_vk(result);
        }
        window->held_index = index;
    }

    // Translate binary acquire semaphore into timelines
    uint64_t acquire_value = window->acquire_count + 1;
    VkSemaphoreSubmitInfo signals[2] = {
        {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = signal_timeline->semaphore, .value = signal_value,  .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},
        {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = window->acquire_timeline,   .value = acquire_value, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},
    };

    fnd_gfx_status status = queue_submit(hardware->present_queue, &(VkSubmitInfo2){
        .sType                      = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount     = 1,
        .pWaitSemaphoreInfos        = &(VkSemaphoreSubmitInfo){
            .sType      = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore  = window->acquire_semaphores[slot],
            .stageMask  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        },
        .signalSemaphoreInfoCount   = 2,
        .pSignalSemaphoreInfos      = signals,
    });
    if (status) return status;

    window->held_index            = FND_GFX_INVALID_INDEX;
    window->acquire_count         = acquire_value;
    window->acquire_values[slot]  = acquire_value;
    *out_index = index;
    return fnd_gfx_status_ok;
}

fnd_gfx_status fnd_gfx_window_present(fnd_gfx_window* window, const fnd_gfx_present_info* info) {
    if (!window || !info)                                                       return fnd_gfx_status_err_invalid_argument;
    if (!timeline_arrays_valid(info->wait_count, info->wait_timelines, info->wait_values)) return fnd_gfx_status_err_invalid_argument;
    if (!window->swapchain || info->image_index >= window->image_count)         return fnd_gfx_status_err_invalid_state;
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

    // Out of date image is released, next acquire rebuilds
    if (result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR) {
        window->needs_rebuild = 1;
        return fnd_gfx_status_ok;
    }
    return status_from_vk(result);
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

fnd_gfx_status fnd_gfx_window_query_image(fnd_gfx_window* window, uint32_t image_index, fnd_gfx_texture** out_image) {
    if (!out_image)                                     return fnd_gfx_status_err_invalid_argument;
    *out_image = NULL;
    if (!window || image_index >= window->image_count)  return fnd_gfx_status_err_invalid_argument;
    *out_image = &window->images[image_index];
    return fnd_gfx_status_ok;
}

fnd_gfx_texture_format fnd_gfx_window_query_format(fnd_gfx_window* window) {
    return fnd_format_from_vk(window->surface_format.format);
}

#else
    #error "No fundatio graphics.h backend set!"
#endif
#endif
