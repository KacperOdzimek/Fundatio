/*
Test for linear_algebra.h and camera.h: algebraic identities, Vulkan clip space and camera invariants.
Run: gcc -std=c11 -Wall -Wextra -Wpedantic -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude tests/mathematics_test.c -o mathematics_test -lm && ./mathematics_test
*/

#include "fundatio/mathematics/camera.h"
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); abort(); } } while (0)

#define EPS 1e-4f

static int near_f(float a, float b)                   { return fabsf(a - b) <= EPS * (1.0f + fabsf(a) + fabsf(b)); }
static int near_v3(fnd_lia_vec3 a, fnd_lia_vec3 b)    { return near_f(a.x, b.x) && near_f(a.y, b.y) && near_f(a.z, b.z); }
static int near_m4(fnd_lia_mat4 a, fnd_lia_mat4 b) {
    for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) if (!near_f(a.m[c][r], b.m[c][r])) return 0;
    return 1;
}

static uint32_t rng = 0x12345678u;
static float rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (float)(rng >> 8) / 8388608.0f - 1.0f; }

static fnd_lia_mat4 rnd_m4(void) {
    fnd_lia_mat4 m;
    for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) m.m[c][r] = rnd();
    return m;
}

// clip space -> normalized device coordinates
static fnd_lia_vec3 ndc(fnd_lia_mat4 projection, fnd_lia_vec3 view_point) {
    fnd_lia_vec4 c = fnd_lia_mat4_mul_vec4(projection, (fnd_lia_vec4){view_point.x, view_point.y, view_point.z, 1.0f});
    return (fnd_lia_vec3){c.x / c.w, c.y / c.w, c.z / c.w};
}

// ===========================
// Linear Algebra

static void test_algebra(void) {
    for (int i = 0; i < 1000; i++) {
        fnd_lia_mat4 a = rnd_m4(), b = rnd_m4(), c = rnd_m4();
        CHECK(near_m4(fnd_lia_mat4_mul(a, fnd_lia_mat4_identity()), a));
        CHECK(near_m4(fnd_lia_mat4_mul(fnd_lia_mat4_mul(a, b), c), fnd_lia_mat4_mul(a, fnd_lia_mat4_mul(b, c))));
        CHECK(near_m4(fnd_lia_mat4_transpose(fnd_lia_mat4_mul(a, b)), fnd_lia_mat4_mul(fnd_lia_mat4_transpose(b), fnd_lia_mat4_transpose(a))));

        // (A * B) v == A (B v)
        fnd_lia_vec4 v  = {rnd(), rnd(), rnd(), rnd()};
        fnd_lia_vec4 l  = fnd_lia_mat4_mul_vec4(fnd_lia_mat4_mul(a, b), v);
        fnd_lia_vec4 r  = fnd_lia_mat4_mul_vec4(a, fnd_lia_mat4_mul_vec4(b, v));
        CHECK(near_f(l.x, r.x) && near_f(l.y, r.y) && near_f(l.z, r.z) && near_f(l.w, r.w));

        // det(AB) == det(A) det(B)
        fnd_lia_mat3 a3, b3;
        fnd_lia_mat2 a2, b2;
        for (int x = 0; x < 3; x++) for (int y = 0; y < 3; y++) { a3.m[x][y] = a.m[x][y]; b3.m[x][y] = b.m[x][y]; }
        for (int x = 0; x < 2; x++) for (int y = 0; y < 2; y++) { a2.m[x][y] = a.m[x][y]; b2.m[x][y] = b.m[x][y]; }
        CHECK(near_f(fnd_lia_mat3_det(fnd_lia_mat3_mul(a3, b3)), fnd_lia_mat3_det(a3) * fnd_lia_mat3_det(b3)));
        CHECK(near_f(fnd_lia_mat2_det(fnd_lia_mat2_mul(a2, b2)), fnd_lia_mat2_det(a2) * fnd_lia_mat2_det(b2)));
        CHECK(near_f(fnd_lia_mat3_det(fnd_lia_mat3_transpose(a3)), fnd_lia_mat3_det(a3)));
    }

    // Counter-clockwise rotations: x -> y about z, y -> z about x, z -> x about y
    float q = FND_LIA_PI * 0.5f;
    CHECK(near_v3(fnd_lia_mat4_transform_dir(fnd_lia_mat4_rotate_z(q), (fnd_lia_vec3){1, 0, 0}), (fnd_lia_vec3){0, 1, 0}));
    CHECK(near_v3(fnd_lia_mat4_transform_dir(fnd_lia_mat4_rotate_x(q), (fnd_lia_vec3){0, 1, 0}), (fnd_lia_vec3){0, 0, 1}));
    CHECK(near_v3(fnd_lia_mat4_transform_dir(fnd_lia_mat4_rotate_y(q), (fnd_lia_vec3){0, 0, 1}), (fnd_lia_vec3){1, 0, 0}));
    fnd_lia_vec2 p2 = fnd_lia_mat3_transform_point(fnd_lia_mat3_mul(fnd_lia_mat3_translate(1, 2), fnd_lia_mat3_rotate(q)), (fnd_lia_vec2){1, 0});
    CHECK(near_f(p2.x, 1) && near_f(p2.y, 3));
    fnd_lia_vec2 d2 = fnd_lia_mat3_transform_dir(fnd_lia_mat3_mul(fnd_lia_mat3_translate(5, 5), fnd_lia_mat3_scale(2, 3)), (fnd_lia_vec2){1, 1});
    CHECK(near_f(d2.x, 2) && near_f(d2.y, 3));

    // translate * scale applies scale first; directions ignore translation
    fnd_lia_mat4 ts = fnd_lia_mat4_mul(fnd_lia_mat4_translate(1, 2, 3), fnd_lia_mat4_scale(2, 3, 4));
    CHECK(near_v3(fnd_lia_mat4_transform_point(ts, (fnd_lia_vec3){1, 1, 1}), (fnd_lia_vec3){3, 5, 7}));
    CHECK(near_v3(fnd_lia_mat4_transform_dir(ts, (fnd_lia_vec3){1, 1, 1}), (fnd_lia_vec3){2, 3, 4}));

    // Normalize keeps zero
    CHECK(near_v3(fnd_lia_vec3_normalize((fnd_lia_vec3){0, 0, 0}), (fnd_lia_vec3){0, 0, 0}));
    CHECK(near_f(fnd_lia_vec4_len(fnd_lia_vec4_normalize((fnd_lia_vec4){1, 2, 3, 4})), 1));
    CHECK(near_f(fnd_lia_vec2_len(fnd_lia_vec2_normalize((fnd_lia_vec2){3, 4})), 1));
}

static void test_affine(void) {
    // Affine round-trip
    fnd_lia_mat4 m = fnd_lia_mat4_mul(fnd_lia_mat4_translate(7, 8, 9), fnd_lia_mat4_mul(fnd_lia_mat4_rotate_y(0.7f), fnd_lia_mat4_scale(2, 3, 4)));
    CHECK(near_m4(fnd_lia_affine3_unpack(fnd_lia_affine3_pack(m)), m));
    fnd_lia_mat3 m3 = fnd_lia_mat3_mul(fnd_lia_mat3_translate(4, 5), fnd_lia_mat3_rotate(1.1f));
    fnd_lia_mat3 u3 = fnd_lia_affine2_unpack(fnd_lia_affine2_pack(m3));
    for (int c = 0; c < 3; c++) for (int r = 0; r < 3; r++) CHECK(near_f(u3.m[c][r], m3.m[c][r]));

    // affine3 is row-major 3x4 (VkTransformMatrixKHR): translation in the last column of each row, 48 bytes
    fnd_lia_affine3 a = fnd_lia_affine3_pack(fnd_lia_mat4_translate(7, 8, 9));
    CHECK(sizeof(fnd_lia_affine3) == 48 && sizeof(fnd_lia_affine2) == 24);
    CHECK(a.m[0][3] == 7 && a.m[1][3] == 8 && a.m[2][3] == 9);
    CHECK(a.m[0][0] == 1 && a.m[1][1] == 1 && a.m[2][2] == 1 && a.m[0][1] == 0);
}

// ===========================
// Projection

static void test_projection(void) {
    float n = 0.1f, f = 100.0f;
    fnd_lia_mat4 p = fnd_cam_perspective(1.0f, 16.0f / 9.0f, n, f);

    // Depth 0 at near, 1 at far, monotonic and inside [0, 1] for the whole frustum
    CHECK(near_f(ndc(p, (fnd_lia_vec3){0, 0, -n}).z, 0));
    CHECK(near_f(ndc(p, (fnd_lia_vec3){0, 0, -f}).z, 1));
    float prev = -1;
    for (float z = n; z <= f; z *= 1.1f) {
        float d = ndc(p, (fnd_lia_vec3){0, 0, -z}).z;
        CHECK(d >= -EPS && d <= 1 + EPS && d > prev);
        prev = d;
    }

    // View +Y is screen up (Vulkan NDC -Y), +X is screen right; frustum edge maps to +-1
    CHECK(ndc(p, (fnd_lia_vec3){0, 1, -5}).y < 0);
    CHECK(ndc(p, (fnd_lia_vec3){1, 0, -5}).x > 0);
    float edge = 5 * tanf(0.5f);
    CHECK(near_f(ndc(p, (fnd_lia_vec3){0, edge, -5}).y, -1));
    CHECK(near_f(ndc(p, (fnd_lia_vec3){edge * 16.0f / 9.0f, 0, -5}).x, 1));

    // Orthographic: corners and depth range
    fnd_lia_mat4 o = fnd_cam_orthographic(-2, 6, -1, 3, 1, 11);
    CHECK(near_v3(ndc(o, (fnd_lia_vec3){-2, 3, -1}), (fnd_lia_vec3){-1, -1, 0}));
    CHECK(near_v3(ndc(o, (fnd_lia_vec3){6, -1, -11}), (fnd_lia_vec3){1, 1, 1}));

    // Pixel coordinates: (0, 0) is top-left, (w, h) bottom-right
    fnd_lia_mat4 px = fnd_cam_orthographic(0, 800, 600, 0, -1, 1);
    CHECK(near_v3(ndc(px, (fnd_lia_vec3){0, 0, 0}), (fnd_lia_vec3){-1, -1, 0.5f}));
    CHECK(near_v3(ndc(px, (fnd_lia_vec3){800, 600, 0}), (fnd_lia_vec3){1, 1, 0.5f}));
}

// ===========================
// Camera

static void test_look_at(void) {
    fnd_lia_vec3 eye = {1, 2, 3}, target = {4, -2, 3};
    fnd_lia_mat4 v = fnd_cam_look_at(eye, target, (fnd_lia_vec3){0, 1, 0});
    CHECK(near_v3(fnd_lia_mat4_transform_point(v, eye), (fnd_lia_vec3){0, 0, 0}));
    CHECK(near_v3(fnd_lia_mat4_transform_point(v, target), (fnd_lia_vec3){0, 0, -5}));
    CHECK(fnd_lia_mat4_transform_dir(v, (fnd_lia_vec3){0, 1, 0}).y > 0);    // world up stays up
}

static void test_basis(void) {
    for (float yaw = -7; yaw <= 7; yaw += 0.37f) {
        for (float pitch = -3; pitch <= 3; pitch += 0.29f) {
            fnd_cam_camera cam = {{1, 2, 3}, yaw, pitch};
            fnd_cam_basis  b   = fnd_cam_camera_query_basis(cam);

            // Orthonormal and right-handed (right x up = -forward), right horizontal
            CHECK(near_f(fnd_lia_vec3_len(b.forward), 1) && near_f(fnd_lia_vec3_len(b.right), 1) && near_f(fnd_lia_vec3_len(b.up), 1));
            CHECK(near_f(fnd_lia_vec3_dot(b.forward, b.right), 0) && near_f(fnd_lia_vec3_dot(b.forward, b.up), 0));
            CHECK(near_f(fnd_lia_vec3_dot(b.right, b.up), 0) && b.right.y == 0);
            CHECK(near_v3(fnd_lia_vec3_cross(b.right, b.up), fnd_lia_vec3_scale(b.forward, -1)));

            // View matrix puts the camera at the origin, looking along -Z
            fnd_lia_mat4 v = fnd_cam_camera_query_view_matrix(cam);
            CHECK(near_v3(fnd_lia_mat4_transform_point(v, cam.position), (fnd_lia_vec3){0, 0, 0}));
            CHECK(near_v3(fnd_lia_mat4_transform_point(v, fnd_lia_vec3_add(cam.position, b.forward)), (fnd_lia_vec3){0, 0, -1}));
            CHECK(near_v3(fnd_lia_mat4_transform_dir(v, b.right), (fnd_lia_vec3){1, 0, 0}));

            // Matches look_at wherever look_at is defined
            if (fabsf(pitch) < 1.5f) {
                fnd_lia_mat4 l = fnd_cam_look_at(cam.position, fnd_lia_vec3_add(cam.position, b.forward), (fnd_lia_vec3){0, 1, 0});
                CHECK(near_m4(v, l));
            }
        }
    }

    // Yaw 0 looks along -Z, positive yaw turns right, positive pitch looks up
    CHECK(near_v3(fnd_cam_camera_query_basis((fnd_cam_camera){{0, 0, 0}, 0, 0}).forward, (fnd_lia_vec3){0, 0, -1}));
    CHECK(fnd_cam_camera_query_basis((fnd_cam_camera){{0, 0, 0}, 0.1f, 0}).forward.x > 0);
    CHECK(fnd_cam_camera_query_basis((fnd_cam_camera){{0, 0, 0}, 0, 0.1f}).forward.y > 0);
}

static void test_rotate(void) {
    fnd_cam_camera cam = {{0, 0, 0}, 0.3f, 0};

    // Limits at or past the pole, and negative limits, are clamped
    fnd_cam_camera_rotate(&cam, 0, 10, FND_LIA_PI * 0.5f);
    CHECK(cam.pitch == FND_CAM_PITCH_LIMIT_MAX);
    fnd_cam_camera_rotate(&cam, 0, -10, 100);
    CHECK(cam.pitch == -FND_CAM_PITCH_LIMIT_MAX);
    fnd_cam_camera_rotate(&cam, 0, 0.5f, -1);
    CHECK(cam.pitch == 0);
    fnd_cam_camera_rotate(&cam, 0, 0.5f, 0.2f);
    CHECK(near_f(cam.pitch, 0.2f));

    // Right does not flip at the limit
    cam.pitch = 0;
    fnd_cam_camera_rotate(&cam, 0, 10, 10);
    CHECK(near_v3(fnd_cam_camera_query_basis(cam).right, (fnd_lia_vec3){cosf(cam.yaw), 0, sinf(cam.yaw)}));

    // Yaw stays in [-pi, pi], so small rotations still register precisely after long sessions
    cam.yaw = 0;
    for (int i = 0; i < 1000000; i++) {
        fnd_cam_camera_rotate(&cam, 0.0123f, 0, 1);
        CHECK(cam.yaw >= -FND_LIA_PI && cam.yaw <= FND_LIA_PI);
    }
    float before = cam.yaw;
    fnd_cam_camera_rotate(&cam, 1e-4f, 0, 1);
    CHECK(fabsf(cam.yaw - before - 1e-4f) < 1e-6f);
}

static void test_free_camera(void) {
    // Single axis moves speed * dt along the view
    fnd_cam_free_camera fc = {{{0, 0, 0}, 0.4f, 0.3f}, 2};
    fnd_cam_free_camera_move_fly(&fc, 1, 0, 0, 0.5f);
    CHECK(near_v3(fc.camera.position, fnd_cam_camera_query_basis(fc.camera).forward));

    // Diagonals are not faster, partial axes stay proportional
    fc.camera.position = (fnd_lia_vec3){0, 0, 0};
    fnd_cam_free_camera_move_fly(&fc, 1, 1, 1, 0.5f);
    CHECK(near_f(fnd_lia_vec3_len(fc.camera.position), 1));
    fc.camera.position = (fnd_lia_vec3){0, 0, 0};
    fnd_cam_free_camera_move_fps(&fc, 1, 1, 0, 0.5f);
    CHECK(near_f(fnd_lia_vec3_len(fc.camera.position), 1));
    fc.camera.position = (fnd_lia_vec3){0, 0, 0};
    fnd_cam_free_camera_move_fps(&fc, 0.5f, 0, 0, 0.5f);
    CHECK(near_f(fnd_lia_vec3_len(fc.camera.position), 0.5f));

    // FPS stays on the ground at any pitch, up is world up
    fc.camera.position = (fnd_lia_vec3){0, 0, 0};
    fc.camera.pitch    = 1.5f;
    fnd_cam_free_camera_move_fps(&fc, 1, 0, 0, 0.5f);
    CHECK(fc.camera.position.y == 0 && near_f(fnd_lia_vec3_len(fc.camera.position), 1));
    fnd_lia_vec3 before = fc.camera.position;
    fnd_cam_free_camera_move_fps(&fc, 0, 0, 1, 0.5f);
    CHECK(near_v3(fnd_lia_vec3_sub(fc.camera.position, before), (fnd_lia_vec3){0, 1, 0}));

    // FPS right matches the view right
    fc.camera.position = (fnd_lia_vec3){0, 0, 0};
    fnd_cam_free_camera_move_fps(&fc, 0, 1, 0, 0.5f);
    CHECK(near_v3(fc.camera.position, fnd_cam_camera_query_basis(fc.camera).right));
}

static void test_orbit_camera(void) {
    fnd_cam_orbit_camera oc = {{{0, 0, 0}, 0, 0}, 1, {1, 2, 3}, 5};

    // Rotate keeps the target in front at distance
    for (int i = 0; i < 100; i++) {
        fnd_cam_orbit_camera_rotate(&oc, 0.21f, 0.13f * (i % 7 - 3), 1.2f);
        fnd_lia_mat4 v = fnd_cam_orbit_camera_query_view_matrix(oc);
        CHECK(near_v3(fnd_lia_mat4_transform_point(v, oc.target), (fnd_lia_vec3){0, 0, -5}));
        CHECK(near_m4(v, fnd_cam_camera_query_view_matrix(oc.camera)));
    }

    // Pan moves target and camera together in the view plane
    fnd_lia_vec3 before = oc.target;
    fnd_cam_orbit_camera_pan(&oc, 1, 1, 1);
    fnd_cam_basis b = fnd_cam_camera_query_basis(oc.camera);
    CHECK(near_f(fnd_lia_vec3_dot(fnd_lia_vec3_sub(oc.target, before), b.forward), 0));
    CHECK(near_v3(fnd_lia_mat4_transform_point(fnd_cam_camera_query_view_matrix(oc.camera), oc.target), (fnd_lia_vec3){0, 0, -5}));

    // Zoom clamps to the minimum distance
    fnd_cam_orbit_camera_zoom(&oc, 2, 1);
    CHECK(near_f(oc.distance, 3));
    fnd_cam_orbit_camera_zoom(&oc, 100, 1);
    CHECK(oc.distance == FND_CAM_ORBIT_DISTANCE_MIN);
    CHECK(near_v3(fnd_lia_vec3_sub(oc.target, oc.camera.position), fnd_lia_vec3_scale(b.forward, FND_CAM_ORBIT_DISTANCE_MIN)));

    // View query honors direct field edits
    oc.distance = 10;
    oc.target   = (fnd_lia_vec3){-4, 0, 9};
    CHECK(near_v3(fnd_lia_mat4_transform_point(fnd_cam_orbit_camera_query_view_matrix(oc), oc.target), (fnd_lia_vec3){0, 0, -10}));
}

int main(void) {
    test_algebra();
    test_affine();
    test_projection();
    test_look_at();
    test_basis();
    test_rotate();
    test_free_camera();
    test_orbit_camera();
    printf("mathematics_test: all passed\n");
    return 0;
}
