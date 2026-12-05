/*
Runtime test for graphics.h on every supported hardware, run with validation layers.
Build shaders: for s in tri.vert tri.frag depth.frag fill.comp; do glslc --target-env=vulkan1.3 tests/graphics/$s -o tests/graphics/$s.spv; done
Build:  gcc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -g -fsanitize=address,undefined -Iinclude tests/graphics_test.c -o graphics_test -lglfw -ldl -pthread
Run:    ./graphics_test tests/graphics [window]
Passes when it prints OK and the output has no "Validation Error".
*/

#define FUNDATIO_GRAPHICS_IMPL
#define FUNDATIO_GRAPHICS_VULKAN
#define FUNDATIO_GRAPHICS_VALIDATE
#include "fundatio/platform/graphics.h"
#define FUNDATIO_THREADS_IMPL
#include "fundatio/platform/threads.h"
#define FUNDATIO_PARTITIONER_IMPL
#include "fundatio/algorithm/partitioner.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CHECK(c)        do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#define CHECK_IS(e, s)  do { fnd_gfx_status r_ = (e); if (r_ != (s)) { fprintf(stderr, "FAIL %s:%d %s = %d, expected %d\n", __FILE__, __LINE__, #e, (int)r_, (int)(s)); exit(1); } } while (0)
#define CHECK_OK(e)     CHECK_IS(e, fnd_gfx_status_ok)

static const char* shader_dir;

static fnd_gfx_shader* load_shader(fnd_gfx_hardware* hw, const char* name) {
    char path[512]; snprintf(path, sizeof(path), "%s/%s.spv", shader_dir, name);
    FILE* f = fopen(path, "rb"); CHECK(f);
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t* code = malloc((size_t)n); CHECK(code && fread(code, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    fnd_gfx_shader* shader;
    CHECK_OK(fnd_gfx_create_shader(&shader, hw, &(fnd_gfx_shader_create_info){code, (uint32_t)n}));
    free(code);
    return shader;
}

// ---- Recording helpers
typedef struct job { void (*fn)(fnd_gfx_commands*, void*); void* p; } job;
static void run_job(fnd_gfx_commands* c, void* p) { job* j = p; j->fn(c, j->p); }

static fnd_gfx_timeline* tl;
static uint64_t          tl_value;

static fnd_gfx_status record(fnd_gfx_hardware* hw, fnd_gfx_command_domain domain, void (*fn)(fnd_gfx_commands*, void*), void* p, fnd_gfx_commands** out) {
    job j = {fn, p};
    return fnd_gfx_create_commands(out, hw, &(fnd_gfx_commands_create_info){.domain = domain, .record = run_job, .params = &j});
}

// Records, submits on domain and waits on CPU
static void execute(fnd_gfx_hardware* hw, fnd_gfx_command_domain domain, uint8_t group, void (*fn)(fnd_gfx_commands*, void*), void* p) {
    fnd_gfx_commands* list;
    CHECK_OK(record(hw, domain, fn, p, &list));
    uint64_t wait = tl_value, signal = ++tl_value;
    CHECK_OK(fnd_gfx_commands_submit(1, &list, &(fnd_gfx_submit_info){
        .work_group = group,
        .wait_count = 1, .wait_timelines = &tl, .wait_values = &wait,
        .signal_count = 1, .signal_timelines = &tl, .signal_values = &signal,
    }));
    CHECK_OK(fnd_gfx_timeline_wait(tl, signal));
    fnd_gfx_free_commands(list);
}

// ---- Buffer round trip
typedef struct buf_rt { fnd_gfx_staging* up; fnd_gfx_staging* down; fnd_gfx_buffer* a; fnd_gfx_buffer* b; uint64_t bytes; } buf_rt;
static void rec_buf_rt(fnd_gfx_commands* c, void* p) {
    buf_rt* r = p;
    CHECK_OK(fnd_gfx_cmd_use_buffer(c, r->a, fnd_gfx_use_none, fnd_gfx_use_copy_target));
    CHECK_OK(fnd_gfx_tcmd_copy_staging_to_buffer(c, r->up, r->a, 0, 0, r->bytes));
    CHECK_OK(fnd_gfx_cmd_use_buffer(c, r->a, fnd_gfx_use_copy_target, fnd_gfx_use_copy_source));
    CHECK_OK(fnd_gfx_cmd_use_buffer(c, r->b, fnd_gfx_use_none, fnd_gfx_use_copy_target));
    CHECK_OK(fnd_gfx_tcmd_copy_buffer_to_buffer(c, r->a, r->b, 0, 0, r->bytes));
    CHECK_OK(fnd_gfx_cmd_use_buffer(c, r->b, fnd_gfx_use_copy_target, fnd_gfx_use_copy_source));
    CHECK_OK(fnd_gfx_tcmd_copy_buffer_to_staging(c, r->b, r->down, 0, 0, r->bytes));
}

// ---- Texture round trip
typedef struct tex_rt { fnd_gfx_staging* up; fnd_gfx_staging* down; fnd_gfx_texture* t; fnd_gfx_texture_region region; uint64_t up_offset; } tex_rt;
static void rec_tex_rt(fnd_gfx_commands* c, void* p) {
    tex_rt* r = p;
    CHECK_OK(fnd_gfx_cmd_use_texture(c, r->t, fnd_gfx_use_none, fnd_gfx_use_copy_target));
    CHECK_OK(fnd_gfx_tcmd_copy_staging_to_texture(c, r->up, r->t, r->up_offset, r->region));
    CHECK_OK(fnd_gfx_cmd_use_texture(c, r->t, fnd_gfx_use_copy_target, fnd_gfx_use_copy_source));
    CHECK_OK(fnd_gfx_tcmd_copy_texture_to_staging(c, r->t, r->down, r->region, 0));
}

// ---- Upload on transfer domain, ends in shader read
typedef struct upload { fnd_gfx_staging* up; fnd_gfx_texture* src; fnd_gfx_buffer* color; uint32_t size; } upload;
static void rec_upload(fnd_gfx_commands* c, void* p) {
    upload* u = p;
    CHECK_OK(fnd_gfx_cmd_use_texture(c, u->src, fnd_gfx_use_none, fnd_gfx_use_copy_target));
    CHECK_OK(fnd_gfx_tcmd_copy_staging_to_texture(c, u->up, u->src, 0, (fnd_gfx_texture_region){.size = {u->size, u->size, 1}}));
    CHECK_OK(fnd_gfx_cmd_use_texture(c, u->src, fnd_gfx_use_copy_target, fnd_gfx_use_shader_read));
    CHECK_OK(fnd_gfx_cmd_use_buffer(c, u->color, fnd_gfx_use_none, fnd_gfx_use_copy_target));
    CHECK_OK(fnd_gfx_tcmd_copy_staging_to_buffer(c, u->up, u->color, (uint64_t)u->size * u->size * 4, 0, 16));
    CHECK_OK(fnd_gfx_cmd_use_buffer(c, u->color, fnd_gfx_use_copy_target, fnd_gfx_use_shader_read));
}

// ---- Render bindless storage buffer + texture + sampler
typedef struct render { fnd_gfx_pipeline* pipe; fnd_gfx_texture* target; fnd_gfx_staging* down; uint32_t constants[4]; uint32_t size; } render;
static void rec_render(fnd_gfx_commands* c, void* p) {
    render* r = p;
    CHECK_OK(fnd_gfx_cmd_use_texture(c, r->target, fnd_gfx_use_none, fnd_gfx_use_color_attachment));
    CHECK_OK(fnd_gfx_gcmd_begin_rendering(c, &(fnd_gfx_gcmd_rendering_info){
        .area_width = r->size, .area_height = r->size, .color_attachments_count = 1,
        .color_attachments = &(fnd_gfx_gcmd_rendering_attachment_info){
            .texture = r->target, .load_op = fnd_gfx_load_op_clear, .store_op = fnd_gfx_store_op_store,
        },
    }));
    CHECK_OK(fnd_gfx_cmd_bind_pipeline(c, r->pipe));
    CHECK_OK(fnd_gfx_gcmd_set_viewport(c, 0, 0, r->size, r->size));
    CHECK_OK(fnd_gfx_gcmd_set_scissors(c, 0, 0, r->size, r->size));
    CHECK_OK(fnd_gfx_cmd_write_constants(c, 0, sizeof(r->constants), r->constants));
    CHECK_OK(fnd_gfx_gcmd_draw(c, 0, 3, 0, 1));
    CHECK_OK(fnd_gfx_gcmd_finish_rendering(c));
    CHECK_OK(fnd_gfx_cmd_use_texture(c, r->target, fnd_gfx_use_color_attachment, fnd_gfx_use_copy_source));
    CHECK_OK(fnd_gfx_tcmd_copy_texture_to_staging(c, r->target, r->down, (fnd_gfx_texture_region){.size = {r->size, r->size, 1}}, 0));
}

// ---- Depth render with unused color attachment 0
typedef struct depth_render { fnd_gfx_pipeline* pipe; fnd_gfx_texture* color; fnd_gfx_texture* depth; fnd_gfx_staging* down; uint32_t size; } depth_render;
static void rec_depth(fnd_gfx_commands* c, void* p) {
    depth_render* r = p;
    CHECK_OK(fnd_gfx_cmd_use_texture(c, r->color, fnd_gfx_use_none, fnd_gfx_use_color_attachment));
    CHECK_OK(fnd_gfx_cmd_use_texture(c, r->depth, fnd_gfx_use_none, fnd_gfx_use_depth_stencil_attachment));
    fnd_gfx_gcmd_rendering_attachment_info colors[2] = {
        {.texture = NULL},
        {.texture = r->color, .load_op = fnd_gfx_load_op_clear, .store_op = fnd_gfx_store_op_store},
    };
    CHECK_OK(fnd_gfx_gcmd_begin_rendering(c, &(fnd_gfx_gcmd_rendering_info){
        .area_width = r->size, .area_height = r->size, .color_attachments_count = 2, .color_attachments = colors,
        .depth_stencil_attachment = &(fnd_gfx_gcmd_rendering_attachment_info){
            .texture = r->depth, .load_op = fnd_gfx_load_op_clear, .store_op = fnd_gfx_store_op_store, .clear_depth = 1.0f,
        },
    }));
    CHECK_OK(fnd_gfx_cmd_bind_pipeline(c, r->pipe));
    CHECK_OK(fnd_gfx_gcmd_set_viewport(c, 0, 0, r->size, r->size));
    CHECK_OK(fnd_gfx_gcmd_set_scissors(c, 0, 0, r->size, r->size));
    CHECK_OK(fnd_gfx_gcmd_draw(c, 0, 3, 0, 1));
    CHECK_OK(fnd_gfx_gcmd_finish_rendering(c));
    CHECK_OK(fnd_gfx_cmd_use_texture(c, r->color, fnd_gfx_use_color_attachment, fnd_gfx_use_copy_source));
    CHECK_OK(fnd_gfx_tcmd_copy_texture_to_staging(c, r->color, r->down, (fnd_gfx_texture_region){.size = {r->size, r->size, 1}}, 0));
}

// ---- Compute fill then readback
typedef struct compute { fnd_gfx_pipeline* pipe; fnd_gfx_buffer* buffer; fnd_gfx_staging* down; uint32_t constants[2]; } compute;
static void rec_compute(fnd_gfx_commands* c, void* p) {
    compute* r = p;
    CHECK_OK(fnd_gfx_cmd_use_buffer(c, r->buffer, fnd_gfx_use_none, fnd_gfx_use_shader_read_write));
    CHECK_OK(fnd_gfx_cmd_bind_pipeline(c, r->pipe));
    CHECK_OK(fnd_gfx_cmd_write_constants(c, 0, sizeof(r->constants), r->constants));
    CHECK_OK(fnd_gfx_ccmd_dispatch(c, (r->constants[1] + 63) / 64, 1, 1));
    CHECK_OK(fnd_gfx_cmd_use_buffer(c, r->buffer, fnd_gfx_use_shader_read_write, fnd_gfx_use_copy_source));
    CHECK_OK(fnd_gfx_tcmd_copy_buffer_to_staging(c, r->buffer, r->down, 0, 0, (uint64_t)r->constants[1] * 4));
}

// ---- Failing recordings, each must make create_commands fail with expected status
typedef struct bad { int which; fnd_gfx_buffer* buffer; fnd_gfx_staging* staging; fnd_gfx_texture* texture; fnd_gfx_pipeline* graphics; fnd_gfx_pipeline* compute;
                     fnd_gfx_status got_first; fnd_gfx_status got_after; fnd_gfx_texture* depth; } bad;
static void rec_bad(fnd_gfx_commands* c, void* p) {
    bad* b = p;
    fnd_gfx_status s = fnd_gfx_status_ok;
    switch (b->which) {
    case 0:  s = fnd_gfx_tcmd_copy_staging_to_buffer(c, b->staging, b->buffer, UINT64_MAX, 0, 2); break;              // offset overflow
    case 1:  s = fnd_gfx_tcmd_copy_staging_to_buffer(c, b->staging, b->buffer, 0, 0, 0); break;                       // zero bytes
    case 2:  s = fnd_gfx_cmd_write_constants(c, 0xFFFFFFFCu, 8, &s); break;                                           // offset wrap
    case 3:  s = fnd_gfx_cmd_use_texture(c, b->texture, fnd_gfx_use_none, fnd_gfx_use_copy_source); break;           // usage missing
    case 4:  s = fnd_gfx_cmd_use_buffer(c, b->buffer, fnd_gfx_use_none, fnd_gfx_use_present); break;                 // present on buffer
    case 5:  s = fnd_gfx_cmd_use_buffer(c, b->buffer, fnd_gfx_use_none, (fnd_gfx_use)99); break;                     // bad enum
    case 6:  s = fnd_gfx_gcmd_draw(c, 0, 3, 0, 1); break;                                                             // outside rendering
    case 7:  s = fnd_gfx_gcmd_finish_rendering(c); break;                                                             // not rendering
    case 8:  s = fnd_gfx_ccmd_dispatch(c, 1, 1, 1); break;                                                            // no pipeline
    case 9:  s = fnd_gfx_cmd_bind_pipeline(c, b->graphics); break;                                                    // graphics on compute domain
    case 10: s = fnd_gfx_gcmd_begin_rendering(c, &(fnd_gfx_gcmd_rendering_info){.area_width = 4, .area_height = 4, .color_attachments_count = 1,
                 .color_attachments = &(fnd_gfx_gcmd_rendering_attachment_info){.texture = b->texture}}); break;       // not an attachment
    case 11: s = fnd_gfx_gcmd_begin_rendering(c, &(fnd_gfx_gcmd_rendering_info){.area_width = 4, .area_height = 4}); break;  // left open
    case 12: s = fnd_gfx_gcmd_set_viewport(c, 0, 0, 0, 10); break;                                                    // zero viewport
    case 13: s = fnd_gfx_gcmd_set_scissors(c, INT32_MAX, 0, 2, 2); break;                                             // scissors overflow
    case 14: s = fnd_gfx_tcmd_copy_staging_to_texture(c, b->staging, b->texture, 0,
                 (fnd_gfx_texture_region){.size = {64, 64, 1}}); break;                                                // region beyond texture
    case 15: s = fnd_gfx_ccmd_dispatch(c, UINT32_MAX, 1, 1); break;                                                   // group count, after bind below
    case 16: s = fnd_gfx_tcmd_copy_buffer_to_buffer(c, b->buffer, b->buffer, 0, 8, 16); break;                       // overlap
    case 17: s = fnd_gfx_tcmd_copy_staging_to_texture(c, b->staging, b->depth, 0,
                 (fnd_gfx_texture_region){.size = {4, 4, 1}}); break;                                                  // depth upload outside graphics
    }
    b->got_first = s;
    b->got_after = fnd_gfx_cmd_use_buffer(c, b->buffer, fnd_gfx_use_none, fnd_gfx_use_copy_target);  // skipped after failure
}
static void rec_bad_dispatch(fnd_gfx_commands* c, void* p) {
    bad* b = p; CHECK_OK(fnd_gfx_cmd_bind_pipeline(c, b->compute)); rec_bad(c, p);
}

static void rec_noop(fnd_gfx_commands* c, void* p) { (void)c; (void)p; }

static void test_failures(fnd_gfx_hardware* hw, fnd_gfx_pipeline* graphics, fnd_gfx_pipeline* compute_pipe) {
    fnd_gfx_buffer* buffer; fnd_gfx_staging* staging; fnd_gfx_texture* texture;
    CHECK_OK(fnd_gfx_create_buffer(&buffer, hw, &(fnd_gfx_buffer_create_info){64, fnd_gfx_buffer_usage_copy_target | fnd_gfx_buffer_usage_copy_source}));
    CHECK_OK(fnd_gfx_create_staging(&staging, hw, &(fnd_gfx_staging_create_info){64}));
    CHECK_OK(fnd_gfx_create_texture(&texture, hw, &(fnd_gfx_texture_create_info){
        .type = fnd_gfx_texture_type_2d, .format = fnd_gfx_texture_format_rgba8_unorm, .usage = fnd_gfx_texture_usage_copy_target | fnd_gfx_texture_usage_sampled,
        .dimensions = {4, 4, 1}, .array_length = 1, .mip_levels = 1}));
    fnd_gfx_texture* depth;
    CHECK_OK(fnd_gfx_create_texture(&depth, hw, &(fnd_gfx_texture_create_info){
        .type = fnd_gfx_texture_type_2d, .format = fnd_gfx_texture_format_depth32_float, .usage = fnd_gfx_texture_usage_copy_target,
        .dimensions = {4, 4, 1}, .array_length = 1, .mip_levels = 1}));

    static const struct { fnd_gfx_command_domain domain; fnd_gfx_status expect; } cases[] = {
        {fnd_gfx_command_domain_transfer, fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_transfer, fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_compute,  fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_transfer, fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_transfer, fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_transfer, fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_graphics, fnd_gfx_status_err_invalid_state},
        {fnd_gfx_command_domain_graphics, fnd_gfx_status_err_invalid_state},
        {fnd_gfx_command_domain_compute,  fnd_gfx_status_err_invalid_state},
        {fnd_gfx_command_domain_compute,  fnd_gfx_status_err_invalid_state},
        {fnd_gfx_command_domain_graphics, fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_graphics, fnd_gfx_status_ok},                       // begin succeeds, list fails at end
        {fnd_gfx_command_domain_graphics, fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_graphics, fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_transfer, fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_compute,  fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_transfer, fnd_gfx_status_err_invalid_argument},
        {fnd_gfx_command_domain_transfer, fnd_gfx_status_err_invalid_state},
    };
    for (int i = 0; i < (int)(sizeof(cases) / sizeof(*cases)); i++) {
        bad b = {i, buffer, staging, texture, graphics, compute_pipe, 99, 99, depth};
        fnd_gfx_commands* list = (fnd_gfx_commands*)1;
        fnd_gfx_status s = record(hw, cases[i].domain, i == 15 ? rec_bad_dispatch : rec_bad, &b, &list);
        if (b.got_first != cases[i].expect) { fprintf(stderr, "case %d: first %d expected %d\n", i, b.got_first, cases[i].expect); exit(1); }
        CHECK(list == NULL);
        if (cases[i].expect) {
            CHECK_IS(s, cases[i].expect);
            CHECK_IS(b.got_after, cases[i].expect);
        }
        else CHECK_IS(s, fnd_gfx_status_err_invalid_state);   // rendering left open
    }

    // Parent of another domain is consumed
    fnd_gfx_commands* parent;
    CHECK_OK(record(hw, fnd_gfx_command_domain_transfer, rec_noop, NULL, &parent));
    fnd_gfx_commands* child = (fnd_gfx_commands*)1;
    job j = {rec_noop, NULL};
    CHECK_IS(fnd_gfx_create_commands(&child, hw, &(fnd_gfx_commands_create_info){
        .domain = fnd_gfx_command_domain_graphics, .parent = parent, .record = run_job, .params = &j}), fnd_gfx_status_err_invalid_argument);
    CHECK(child == NULL);
    CHECK_IS(fnd_gfx_create_commands(&child, hw, &(fnd_gfx_commands_create_info){.domain = fnd_gfx_command_domain_graphics}), fnd_gfx_status_err_invalid_argument);

    // Create validation
    fnd_gfx_buffer*  nb = (fnd_gfx_buffer*)1;
    fnd_gfx_texture* nt = (fnd_gfx_texture*)1;
    CHECK_IS(fnd_gfx_create_buffer(&nb, hw, &(fnd_gfx_buffer_create_info){0, fnd_gfx_buffer_usage_storage}), fnd_gfx_status_err_invalid_argument); CHECK(!nb);
    CHECK_IS(fnd_gfx_create_buffer(&nb, hw, NULL), fnd_gfx_status_err_invalid_argument);
    CHECK_IS(fnd_gfx_create_buffer(NULL, hw, &(fnd_gfx_buffer_create_info){16, fnd_gfx_buffer_usage_storage}), fnd_gfx_status_err_invalid_argument);
    CHECK_IS(fnd_gfx_create_buffer(&nb, hw, &(fnd_gfx_buffer_create_info){UINT64_MAX, fnd_gfx_buffer_usage_storage}), fnd_gfx_status_err_unsupported);
    CHECK_IS(fnd_gfx_create_texture(&nt, hw, &(fnd_gfx_texture_create_info){
        .type = fnd_gfx_texture_type_2d, .format = fnd_gfx_texture_format_rgba8_unorm, .usage = fnd_gfx_texture_usage_sampled,
        .dimensions = {4, 4, 1}, .array_length = 1, .mip_levels = 4}), fnd_gfx_status_err_invalid_argument);    // 4x4 has 3 mips
    CHECK(!nt);
    CHECK_IS(fnd_gfx_create_texture(&nt, hw, &(fnd_gfx_texture_create_info){
        .type = fnd_gfx_texture_type_2d, .format = fnd_gfx_texture_format_depth32_float, .usage = fnd_gfx_texture_usage_color_attachment,
        .dimensions = {4, 4, 1}, .array_length = 1, .mip_levels = 1}), fnd_gfx_status_err_invalid_argument);
    CHECK_IS(fnd_gfx_create_texture(&nt, hw, &(fnd_gfx_texture_create_info){
        .type = (fnd_gfx_texture_type)77, .format = fnd_gfx_texture_format_rgba8_unorm, .usage = fnd_gfx_texture_usage_sampled,
        .dimensions = {4, 4, 1}, .array_length = 1, .mip_levels = 1}), fnd_gfx_status_err_invalid_argument);
    fnd_gfx_sampler* ns;
    CHECK_IS(fnd_gfx_create_sampler(&ns, hw, &(fnd_gfx_sampler_create_info){.min_lod = 2, .max_lod = 1}), fnd_gfx_status_err_invalid_argument);
    uint32_t idx = 5;
    CHECK_IS(fnd_gfx_buffer_bind(buffer, fnd_gfx_resource_type_storage_buffer, &idx), fnd_gfx_status_err_invalid_argument);
    CHECK(idx == FND_GFX_INVALID_INDEX);
    fnd_gfx_shader* nsh;
    uint32_t garbage[2] = {0xDEADBEEF, 0};
    CHECK_IS(fnd_gfx_create_shader(&nsh, hw, &(fnd_gfx_shader_create_info){garbage, 8}), fnd_gfx_status_err_invalid_argument);

    // Submit validation
    fnd_gfx_commands* ok_list;
    CHECK_OK(record(hw, fnd_gfx_command_domain_transfer, rec_noop, NULL, &ok_list));
    CHECK_IS(fnd_gfx_commands_submit(1, &ok_list, &(fnd_gfx_submit_info){.work_group = 200}), fnd_gfx_status_err_invalid_argument);
    CHECK_IS(fnd_gfx_commands_submit(1, &ok_list, &(fnd_gfx_submit_info){.wait_count = 1}), fnd_gfx_status_err_invalid_argument);
    CHECK_IS(fnd_gfx_commands_submit(0, &ok_list, &(fnd_gfx_submit_info){0}), fnd_gfx_status_err_invalid_argument);

    // Commands outside the recorder callback record nothing; the finished list stays usable
    CHECK_IS(fnd_gfx_tcmd_copy_staging_to_buffer(ok_list, staging, buffer, 0, 0, 16), fnd_gfx_status_err_invalid_state);
    CHECK_OK(fnd_gfx_commands_submit(1, &ok_list, &(fnd_gfx_submit_info){0}));
    CHECK_OK(fnd_gfx_hardware_wait_idle(hw));
    fnd_gfx_free_commands(ok_list);

    // Timeline must increase
    CHECK_IS(fnd_gfx_timeline_signal(tl, tl_value), fnd_gfx_status_err_invalid_argument);
    uint64_t v; CHECK_OK(fnd_gfx_timeline_query_value(tl, &v)); CHECK(v == tl_value);

    fnd_gfx_free_buffer(buffer); fnd_gfx_free_staging(staging); fnd_gfx_free_texture(texture); fnd_gfx_free_texture(depth);
    printf("failures ok\n");
}

// ---- Window frames
typedef struct frame { fnd_gfx_texture* image; fnd_gfx_color color; } frame;
static void rec_frame(fnd_gfx_commands* c, void* p) {
    frame* f = p;
    fnd_gfx_texture_dimensions d = fnd_gfx_texture_query_dimensions(f->image);
    CHECK_OK(fnd_gfx_cmd_use_texture(c, f->image, fnd_gfx_use_none, fnd_gfx_use_color_attachment));
    CHECK_OK(fnd_gfx_gcmd_begin_rendering(c, &(fnd_gfx_gcmd_rendering_info){
        .area_width = d.width, .area_height = d.height, .color_attachments_count = 1,
        .color_attachments = &(fnd_gfx_gcmd_rendering_attachment_info){
            .texture = f->image, .load_op = fnd_gfx_load_op_clear, .store_op = fnd_gfx_store_op_store, .clear_color = f->color},
    }));
    CHECK_OK(fnd_gfx_gcmd_finish_rendering(c));
    CHECK_OK(fnd_gfx_cmd_use_texture(c, f->image, fnd_gfx_use_color_attachment, fnd_gfx_use_present));
}

static void test_window(fnd_gfx_hardware* hw, int disable_vsync) {
    fnd_gfx_window* w;
    CHECK_IS(fnd_gfx_create_window(&w, hw, &(fnd_gfx_window_create_info){.title = "t", .width = 0, .height = 10}), fnd_gfx_status_err_invalid_argument);
    CHECK_OK(fnd_gfx_create_window(&w, hw, &(fnd_gfx_window_create_info){.title = "fundatio test", .width = 320, .height = 240, .image_count = 3, .disable_vsync = disable_vsync}));
    fnd_gfx_timeline* acquire; CHECK_OK(fnd_gfx_create_timeline(&acquire, hw, &(fnd_gfx_timeline_create_info){0}));
    uint64_t acquired = 0;
    int presented = 0;
    for (int i = 0; i < 120; i++) {
        uint32_t index;
        fnd_gfx_status s = fnd_gfx_window_acquire(w, acquire, ++acquired, &index);
        if (s == fnd_gfx_status_err_not_ready) { acquired--; struct timespec ts = {0, 5000000}; nanosleep(&ts, NULL); continue; }
        CHECK_OK(s);
        frame f = {NULL, {(float)(i % 60) / 60.0f, 0.2f, 0.4f, 1.0f}};
        CHECK_OK(fnd_gfx_window_query_image(w, index, &f.image));
        fnd_gfx_commands* list; CHECK_OK(record(hw, fnd_gfx_command_domain_graphics, rec_frame, &f, &list));
        uint64_t wait_values[2] = {acquired, tl_value}, signal = ++tl_value;
        fnd_gfx_timeline* waits[2] = {acquire, tl};
        CHECK_OK(fnd_gfx_commands_submit(1, &list, &(fnd_gfx_submit_info){
            .wait_count = 2, .wait_timelines = waits, .wait_values = wait_values,
            .signal_count = 1, .signal_timelines = &tl, .signal_values = &signal}));
        CHECK_OK(fnd_gfx_window_present(w, &(fnd_gfx_present_info){.image_index = index, .wait_count = 1, .wait_timelines = &tl, .wait_values = &signal}));
        CHECK_OK(fnd_gfx_timeline_wait(tl, signal));
        fnd_gfx_free_commands(list);
        presented++;
    }
    CHECK(presented > 0);
    fnd_gfx_texture* image; CHECK_IS(fnd_gfx_window_query_image(w, 99, &image), fnd_gfx_status_err_invalid_argument);
    fnd_gfx_free_timeline(acquire);
    fnd_gfx_free_window(w);
    printf("window ok (%d frames, %s)\n", presented, disable_vsync ? "no vsync" : "vsync");
}

static void test_hardware(fnd_gfx_library* lib, uint32_t index, int windowed) {
    const char* name; CHECK_OK(fnd_gfx_library_query_hardware_name(lib, index, &name));
    printf("== %s\n", name);
    fnd_gfx_hardware* hw;
    CHECK_OK(fnd_gfx_create_hardware(&hw, lib, &(fnd_gfx_hardware_create_info){
        .hardware_index = index, .enable_windowing = windowed,
        .work_groups_per_domain = {2, 2, 2},
        .shader_resources_limit = {16, 64, 64, 16, 16},
    }));
    CHECK_OK(fnd_gfx_create_timeline(&tl, hw, &(fnd_gfx_timeline_create_info){0})); tl_value = 0;

    // Buffers on every domain and work group
    for (int d = 0; d < fnd_gfx_command_domain_count; d++) for (uint8_t g = 0; g < 2; g++) {
        const uint64_t bytes = 3 << 20;
        buf_rt r = {.bytes = bytes};
        CHECK_OK(fnd_gfx_create_staging(&r.up,   hw, &(fnd_gfx_staging_create_info){bytes}));
        CHECK_OK(fnd_gfx_create_staging(&r.down, hw, &(fnd_gfx_staging_create_info){bytes}));
        CHECK_OK(fnd_gfx_create_buffer(&r.a, hw, &(fnd_gfx_buffer_create_info){bytes, fnd_gfx_buffer_usage_copy_source | fnd_gfx_buffer_usage_copy_target}));
        CHECK_OK(fnd_gfx_create_buffer(&r.b, hw, &(fnd_gfx_buffer_create_info){bytes, fnd_gfx_buffer_usage_copy_source | fnd_gfx_buffer_usage_copy_target}));
        uint8_t* up = fnd_gfx_staging_query_pointer(r.up);
        for (uint64_t i = 0; i < bytes; i++) up[i] = (uint8_t)(i * 31 + (uint64_t)d * 7 + g);
        memset(fnd_gfx_staging_query_pointer(r.down), 0, bytes);
        execute(hw, (fnd_gfx_command_domain)d, g, rec_buf_rt, &r);
        CHECK(memcmp(up, fnd_gfx_staging_query_pointer(r.down), bytes) == 0);
        fnd_gfx_free_buffer(r.a); fnd_gfx_free_buffer(r.b); fnd_gfx_free_staging(r.up); fnd_gfx_free_staging(r.down);
    }
    printf("buffers ok\n");

    // Texture sub region round trip on every domain
    for (int d = 0; d < fnd_gfx_command_domain_count; d++) {
        tex_rt r = {.region = {.mip_level = 1, .array_layer = 1, .size = {32, 32, 1}}, .up_offset = 4};
        CHECK_OK(fnd_gfx_create_texture(&r.t, hw, &(fnd_gfx_texture_create_info){
            .type = fnd_gfx_texture_type_2d, .format = fnd_gfx_texture_format_rgba8_unorm,
            .usage = fnd_gfx_texture_usage_copy_source | fnd_gfx_texture_usage_copy_target,
            .dimensions = {64, 64, 1}, .array_length = 2, .mip_levels = 7,
        }));
        CHECK_OK(fnd_gfx_create_staging(&r.up,   hw, &(fnd_gfx_staging_create_info){1 << 16}));
        CHECK_OK(fnd_gfx_create_staging(&r.down, hw, &(fnd_gfx_staging_create_info){1 << 16}));
        uint8_t* up = fnd_gfx_staging_query_pointer(r.up);
        for (int i = 0; i < 32 * 32 * 4; i++) up[4 + i] = (uint8_t)(i * 13);
        execute(hw, (fnd_gfx_command_domain)d, 0, rec_tex_rt, &r);
        CHECK(memcmp(up + 4, fnd_gfx_staging_query_pointer(r.down), 32 * 32 * 4) == 0);
        fnd_gfx_free_texture(r.t); fnd_gfx_free_staging(r.up); fnd_gfx_free_staging(r.down);
    }
    printf("textures ok\n");

    // Render, upload on transfer domain, draw on graphics
    const uint32_t S = 64;
    fnd_gfx_shader* vs = load_shader(hw, "tri.vert");
    fnd_gfx_shader* fs = load_shader(hw, "tri.frag");
    fnd_gfx_shader* ds = load_shader(hw, "depth.frag");
    fnd_gfx_shader* cs = load_shader(hw, "fill.comp");
    fnd_gfx_texture_format fmt = fnd_gfx_texture_format_rgba8_unorm;
    fnd_gfx_pipeline* pipe;
    CHECK_OK(fnd_gfx_create_graphics_pipeline(&pipe, hw, &(fnd_gfx_graphics_pipeline_create_info){
        .shaders = {vs, fs},
        .attachment_state = {.color_attachments_count = 1, .color_attachments_formats = &fmt},
        .input_assembler_state = {fnd_gfx_primitive_topology_triangle_list},
        .depth_stencil_state = {.depth_compare_op = fnd_gfx_compare_op_always},
    }));
    {
        fnd_gfx_texture* src; fnd_gfx_texture* target; fnd_gfx_buffer* color; fnd_gfx_sampler* smp; fnd_gfx_staging* up; fnd_gfx_staging* down;
        CHECK_OK(fnd_gfx_create_texture(&src, hw, &(fnd_gfx_texture_create_info){
            .type = fnd_gfx_texture_type_2d, .format = fmt, .usage = fnd_gfx_texture_usage_copy_target | fnd_gfx_texture_usage_sampled,
            .dimensions = {S, S, 1}, .array_length = 1, .mip_levels = 1}));
        CHECK_OK(fnd_gfx_create_texture(&target, hw, &(fnd_gfx_texture_create_info){
            .type = fnd_gfx_texture_type_2d, .format = fmt, .usage = fnd_gfx_texture_usage_color_attachment | fnd_gfx_texture_usage_copy_source,
            .dimensions = {S, S, 1}, .array_length = 1, .mip_levels = 1}));
        CHECK_OK(fnd_gfx_create_buffer(&color, hw, &(fnd_gfx_buffer_create_info){16, fnd_gfx_buffer_usage_storage | fnd_gfx_buffer_usage_copy_target}));
        CHECK_OK(fnd_gfx_create_sampler(&smp, hw, &(fnd_gfx_sampler_create_info){0}));
        CHECK_OK(fnd_gfx_create_staging(&up,   hw, &(fnd_gfx_staging_create_info){S * S * 4 + 16}));
        CHECK_OK(fnd_gfx_create_staging(&down, hw, &(fnd_gfx_staging_create_info){S * S * 4}));

        uint8_t* u = fnd_gfx_staging_query_pointer(up);
        for (uint32_t y = 0; y < S; y++) for (uint32_t x = 0; x < S; x++) {
            uint8_t* px = u + (y * S + x) * 4; px[0] = (uint8_t)(x * 4); px[1] = (uint8_t)(y * 4); px[2] = 0; px[3] = 255;
        }
        float blue[4] = {0, 0, 0.5f, 0}; memcpy(u + S * S * 4, blue, 16);

        render r = {pipe, target, down, {0}, S};
        CHECK_OK(fnd_gfx_buffer_bind(color, fnd_gfx_resource_type_storage_buffer, &r.constants[0]));
        CHECK_OK(fnd_gfx_texture_bind(src, fnd_gfx_resource_type_sampled_texture, &r.constants[1]));
        CHECK_OK(fnd_gfx_sampler_bind(smp, &r.constants[2]));
        uint32_t again; CHECK_OK(fnd_gfx_buffer_bind(color, fnd_gfx_resource_type_storage_buffer, &again)); CHECK(again == r.constants[0]);

        upload upl = {up, src, color, S};
        execute(hw, fnd_gfx_command_domain_transfer, 0, rec_upload, &upl);
        execute(hw, fnd_gfx_command_domain_graphics, 1, rec_render, &r);

        const uint8_t* d = fnd_gfx_staging_query_pointer(down);
        for (uint32_t y = 0; y < S; y++) for (uint32_t x = 0; x < S; x++) {
            const uint8_t* px = d + (y * S + x) * 4;
            CHECK(px[0] == (uint8_t)(x * 4) && px[1] == (uint8_t)(y * 4) && (px[2] == 127 || px[2] == 128) && px[3] == 255);
        }
        fnd_gfx_free_texture(src); fnd_gfx_free_texture(target); fnd_gfx_free_buffer(color);
        fnd_gfx_free_sampler(smp); fnd_gfx_free_staging(up); fnd_gfx_free_staging(down);
    }
    printf("render ok\n");

    // Depth with unused color attachment
    {
        fnd_gfx_texture_format formats[2] = {fnd_gfx_texture_format_undefined, fmt};
        fnd_gfx_pipeline* dp;
        CHECK_OK(fnd_gfx_create_graphics_pipeline(&dp, hw, &(fnd_gfx_graphics_pipeline_create_info){
            .shaders = {vs, ds},
            .attachment_state = {.color_attachments_count = 2, .color_attachments_formats = formats,
                                 .depth_stencil_format = fnd_gfx_texture_format_depth32_float},
            .input_assembler_state = {fnd_gfx_primitive_topology_triangle_list},
            .depth_stencil_state = {.depth_test_enable = 1, .depth_write_enable = 1, .depth_compare_op = fnd_gfx_compare_op_less},
        }));
        depth_render r = {dp, NULL, NULL, NULL, S};
        CHECK_OK(fnd_gfx_create_texture(&r.color, hw, &(fnd_gfx_texture_create_info){
            .type = fnd_gfx_texture_type_2d, .format = fmt, .usage = fnd_gfx_texture_usage_color_attachment | fnd_gfx_texture_usage_copy_source,
            .dimensions = {S, S, 1}, .array_length = 1, .mip_levels = 1}));
        CHECK_OK(fnd_gfx_create_texture(&r.depth, hw, &(fnd_gfx_texture_create_info){
            .type = fnd_gfx_texture_type_2d, .format = fnd_gfx_texture_format_depth32_float, .usage = fnd_gfx_texture_usage_depth_stencil_attachment,
            .dimensions = {S, S, 1}, .array_length = 1, .mip_levels = 1}));
        CHECK_OK(fnd_gfx_create_staging(&r.down, hw, &(fnd_gfx_staging_create_info){S * S * 4}));
        execute(hw, fnd_gfx_command_domain_graphics, 0, rec_depth, &r);
        const uint8_t* d = fnd_gfx_staging_query_pointer(r.down);
        for (uint32_t i = 0; i < S * S; i++) CHECK(d[i * 4] == 0 && d[i * 4 + 1] == 255 && d[i * 4 + 2] == 0 && d[i * 4 + 3] == 255);
        fnd_gfx_free_texture(r.color); fnd_gfx_free_texture(r.depth); fnd_gfx_free_staging(r.down); fnd_gfx_free_pipeline(dp);
    }
    printf("depth ok\n");

    // Compute on compute and graphics domains
    fnd_gfx_pipeline* cp;
    CHECK_OK(fnd_gfx_create_compute_pipeline(&cp, hw, &(fnd_gfx_compute_pipeline_create_info){cs}));
    for (int d = fnd_gfx_command_domain_compute; d <= fnd_gfx_command_domain_graphics; d++) {
        const uint32_t N = 1000;
        compute r = {cp, NULL, NULL, {0, N}};
        CHECK_OK(fnd_gfx_create_buffer(&r.buffer, hw, &(fnd_gfx_buffer_create_info){N * 4, fnd_gfx_buffer_usage_storage | fnd_gfx_buffer_usage_copy_source}));
        CHECK_OK(fnd_gfx_create_staging(&r.down, hw, &(fnd_gfx_staging_create_info){N * 4}));
        CHECK_OK(fnd_gfx_buffer_bind(r.buffer, fnd_gfx_resource_type_storage_buffer, &r.constants[0]));
        execute(hw, (fnd_gfx_command_domain)d, 1, rec_compute, &r);
        const uint32_t* v = fnd_gfx_staging_query_pointer(r.down);
        for (uint32_t i = 0; i < N; i++) CHECK(v[i] == i * 2 + 1);
        fnd_gfx_free_buffer(r.buffer); fnd_gfx_free_staging(r.down);
    }
    printf("compute ok\n");

    test_failures(hw, pipe, cp);

    // Bind index exhaustion and reuse
    {
        fnd_gfx_buffer* bufs[65];
        for (int i = 0; i < 65; i++) {
            CHECK_OK(fnd_gfx_create_buffer(&bufs[i], hw, &(fnd_gfx_buffer_create_info){256, fnd_gfx_buffer_usage_storage}));
            uint32_t idx;
            CHECK_IS(fnd_gfx_buffer_bind(bufs[i], fnd_gfx_resource_type_storage_buffer, &idx), i < 64 ? fnd_gfx_status_ok : fnd_gfx_status_err_limit_reached);
        }
        fnd_gfx_free_buffer(bufs[10]);
        uint32_t idx; CHECK_OK(fnd_gfx_buffer_bind(bufs[64], fnd_gfx_resource_type_storage_buffer, &idx));
        for (int i = 0; i < 65; i++) if (i != 10) fnd_gfx_free_buffer(bufs[i]);
    }
    printf("binds ok\n");

    // Many allocations across pools, empty pools are released
    {
        enum { N = 600 };
        static fnd_gfx_buffer* bufs[N];
        for (int round = 0; round < 3; round++) {
            for (int i = 0; i < N; i++) CHECK_OK(fnd_gfx_create_buffer(&bufs[i], hw, &(fnd_gfx_buffer_create_info){(uint64_t)(1 + i % 7) << 18, fnd_gfx_buffer_usage_storage}));
            for (int i = 0; i < N; i += 2) fnd_gfx_free_buffer(bufs[i]);
            for (int i = 1; i < N; i += 2) fnd_gfx_free_buffer(bufs[i]);
            uint32_t pools = 0;
            for (uint32_t t = 0; t < VK_MAX_MEMORY_TYPES; t++) for (int k = 0; k < memory_kind_count; k++)
                for (memory_pool* p = hw->memory_allocators[t][k].first_pool; p; p = p->next) { pools++; CHECK(p->allocations == 0); }
            CHECK(pools <= 2 * VK_MAX_MEMORY_TYPES);
            for (uint32_t t = 0; t < VK_MAX_MEMORY_TYPES; t++) for (int k = 0; k < memory_kind_count; k++)
                CHECK(!hw->memory_allocators[t][k].first_pool || !hw->memory_allocators[t][k].first_pool->next);
        }
    }
    printf("allocations ok\n");

    if (windowed) { test_window(hw, 0); test_window(hw, 1); }

    fnd_gfx_free_pipeline(pipe); fnd_gfx_free_pipeline(cp);
    fnd_gfx_free_shader(vs); fnd_gfx_free_shader(fs); fnd_gfx_free_shader(ds); fnd_gfx_free_shader(cs);
    fnd_gfx_free_timeline(tl);
    fnd_gfx_free_hardware(hw);
}

int main(int argc, char** argv) {
    shader_dir   = argc > 1 ? argv[1] : ".";
    int windowed = argc > 2;

    fnd_gfx_library* lib = (fnd_gfx_library*)1;
    CHECK_IS(fnd_gfx_create_library(&lib, NULL), fnd_gfx_status_err_invalid_argument); CHECK(!lib);
    CHECK_OK(fnd_gfx_create_library(&lib, &(fnd_gfx_library_create_info){.enable_windowing = windowed}));
    fnd_gfx_library* second;
    CHECK_IS(fnd_gfx_create_library(&second, &(fnd_gfx_library_create_info){0}), fnd_gfx_status_err_invalid_state);
    const char* name;
    CHECK_IS(fnd_gfx_library_query_hardware_name(lib, 999, &name), fnd_gfx_status_err_invalid_argument); CHECK(!name);

    for (uint32_t i = 0; i < fnd_gfx_library_query_hardware_count(lib); i++) {
        CHECK_OK(fnd_gfx_library_query_hardware_name(lib, i, &name));
        if (fnd_gfx_library_query_hardware_support(lib, i)) { printf("skip %s\n", name); continue; }
        test_hardware(lib, i, windowed && !fnd_gfx_library_query_hardware_windowing_support(lib, i));
    }
    fnd_gfx_free_library(lib);
    printf("OK\n");
    return 0;
}
