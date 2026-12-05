/*
----------------------------------------------------------------
Contents:
This file provides camera mathematics and prefab movement systems (free and orbit camera).

----------------------------------------------------------------
Code info:
- fnd_cam prefix
- header only, no implementation macro
- linear_algebra.h dependant

----------------------------------------------------------------
Notes:
- World is right-handed and Y up; view space looks along -Z
- Projections output Vulkan clip space (graphics.h): depth 0 at z_near to 1 at z_far, Y flipped so +Y is screen up
- Yaw 0 looks along -Z, positive yaw turns right (towards +X), positive pitch looks up
- Yaw is kept in [-pi, pi] so long sessions don't lose float precision
- Pitch is limited below +-pi/2 by the rotate functions, so the camera never flips over the poles
- Movement axes are usually in [-1, 1]; a combined move longer than 1 is shortened to 1 so diagonals are not faster
*/

#ifndef FUNDATIO_CAMERA_H
#define FUNDATIO_CAMERA_H

#if !defined(__STDC_VERSION__) || __STDC_VERSION__ < 201112L
    #error "fundatio: C11 or newer C compiler required"
#endif

#include "fundatio/mathematics/linear_algebra.h"

#define FND_CAM_PITCH_LIMIT_MAX     (FND_LIA_PI * 0.5f - 0.001f)    // largest pitch_limit accepted by rotate
#define FND_CAM_ORBIT_DISTANCE_MIN  0.001f                          // orbit zoom never gets closer

// ===========================
// Projection

// fov_y_rad in (0, pi), aspect = width / height > 0, 0 < z_near < z_far
static inline fnd_lia_mat4 fnd_cam_perspective(float fov_y_rad, float aspect, float z_near, float z_far) {
    fnd_lia_mat4 m = {0};
    float tan_half_fov = tanf(fov_y_rad * 0.5f);

    m.m[0][0] = 1.0f / (aspect * tan_half_fov);
    m.m[1][1] = -1.0f / tan_half_fov;
    m.m[2][2] = z_far / (z_near - z_far);
    m.m[2][3] = -1.0f;
    m.m[3][2] = (z_near * z_far) / (z_near - z_far);
    return m;
}

// left != right, bottom != top, z_near != z_far; top maps to the top of the screen
// (pixel coordinates with y down: bottom = height, top = 0)
static inline fnd_lia_mat4 fnd_cam_orthographic(float left, float right, float bottom, float top, float z_near, float z_far) {
    fnd_lia_mat4 m = {0};

    m.m[0][0] = 2.0f / (right - left);
    m.m[1][1] = -2.0f / (top - bottom);
    m.m[2][2] = 1.0f / (z_near - z_far);
    m.m[3][0] = -(right + left) / (right - left);
    m.m[3][1] = (top + bottom) / (top - bottom);
    m.m[3][2] = z_near / (z_near - z_far);
    m.m[3][3] = 1.0f;
    return m;
}

// ===========================
// View

// view matrix from an orthonormal right-handed basis placed at eye
static inline fnd_lia_mat4 fnd_cam__view_from_basis(fnd_lia_vec3 eye, fnd_lia_vec3 r, fnd_lia_vec3 u, fnd_lia_vec3 f) {
    fnd_lia_mat4 m;
    m.m[0][0] = r.x;  m.m[0][1] = u.x;  m.m[0][2] = -f.x;  m.m[0][3] = 0.0f;
    m.m[1][0] = r.y;  m.m[1][1] = u.y;  m.m[1][2] = -f.y;  m.m[1][3] = 0.0f;
    m.m[2][0] = r.z;  m.m[2][1] = u.z;  m.m[2][2] = -f.z;  m.m[2][3] = 0.0f;
    m.m[3][0] = -fnd_lia_vec3_dot(r, eye);
    m.m[3][1] = -fnd_lia_vec3_dot(u, eye);
    m.m[3][2] = fnd_lia_vec3_dot(f, eye);
    m.m[3][3] = 1.0f;
    return m;
}

// target != eye, up not parallel to target - eye
static inline fnd_lia_mat4 fnd_cam_look_at(fnd_lia_vec3 eye, fnd_lia_vec3 target, fnd_lia_vec3 up) {
    fnd_lia_vec3 f = fnd_lia_vec3_normalize(fnd_lia_vec3_sub(target, eye));
    fnd_lia_vec3 r = fnd_lia_vec3_normalize(fnd_lia_vec3_cross(f, up));
    return fnd_cam__view_from_basis(eye, r, fnd_lia_vec3_cross(r, f), f);
}

// ===========================
// Camera

typedef struct fnd_cam_camera {
    fnd_lia_vec3 position;
    float        yaw;       // radians
    float        pitch;     // radians
} fnd_cam_camera;

typedef struct fnd_cam_basis {
    fnd_lia_vec3 forward;
    fnd_lia_vec3 right;     // always horizontal
    fnd_lia_vec3 up;
} fnd_cam_basis;

// orthonormal, well defined for any yaw and pitch
static inline fnd_cam_basis fnd_cam_camera_query_basis(fnd_cam_camera cam) {
    float sy = sinf(cam.yaw),   cy = cosf(cam.yaw);
    float sp = sinf(cam.pitch), cp = cosf(cam.pitch);
    return (fnd_cam_basis){
        .forward = { sy * cp,  sp, -cy * cp },
        .right   = { cy,       0.0f, sy     },
        .up      = { -sy * sp, cp,  cy * sp },
    };
}

static inline fnd_lia_mat4 fnd_cam_camera_query_view_matrix(fnd_cam_camera cam) {
    fnd_cam_basis b = fnd_cam_camera_query_basis(cam);
    return fnd_cam__view_from_basis(cam.position, b.right, b.up, b.forward);
}

// pitch_limit is clamped to [0, FND_CAM_PITCH_LIMIT_MAX]
static inline void fnd_cam_camera_rotate(fnd_cam_camera* cam, float delta_yaw, float delta_pitch, float pitch_limit) {
    pitch_limit = fnd_lia_float_clamp(pitch_limit, 0.0f, FND_CAM_PITCH_LIMIT_MAX);
    cam->yaw    = remainderf(cam->yaw + delta_yaw, 2.0f * FND_LIA_PI);
    cam->pitch  = fnd_lia_float_clamp(cam->pitch + delta_pitch, -pitch_limit, pitch_limit);
}

// ===========================
// Free Camera (freely flying, rotate with fnd_cam_camera_rotate)

typedef struct fnd_cam_free_camera {
    fnd_cam_camera camera;
    float          speed;   // units per second
} fnd_cam_free_camera;

static inline void fnd_cam__free_camera_step(fnd_cam_free_camera* free_cam, fnd_lia_vec3 move, float dt) {
    float len  = fnd_lia_vec3_len(move);
    float step = free_cam->speed * dt / (len > 1.0f ? len : 1.0f);
    free_cam->camera.position = fnd_lia_vec3_add(free_cam->camera.position, fnd_lia_vec3_scale(move, step));
}

// 6-DOF movement relative to the view orientation
static inline void fnd_cam_free_camera_move_fly(fnd_cam_free_camera* free_cam, float forward_axis, float right_axis, float up_axis, float dt) {
    fnd_cam_basis b    = fnd_cam_camera_query_basis(free_cam->camera);
    fnd_lia_vec3  move = fnd_lia_vec3_add(fnd_lia_vec3_add(fnd_lia_vec3_scale(b.forward, forward_axis),
                                                           fnd_lia_vec3_scale(b.right,   right_axis)),
                                          fnd_lia_vec3_scale(b.up, up_axis));
    fnd_cam__free_camera_step(free_cam, move, dt);
}

// Ground movement: forward and right stay on the horizontal plane, up is world up
static inline void fnd_cam_free_camera_move_fps(fnd_cam_free_camera* free_cam, float forward_axis, float right_axis, float up_axis, float dt) {
    float sy = sinf(free_cam->camera.yaw), cy = cosf(free_cam->camera.yaw);
    fnd_lia_vec3 move = {
        sy * forward_axis + cy * right_axis,
        up_axis,
        -cy * forward_axis + sy * right_axis
    };
    fnd_cam__free_camera_step(free_cam, move, dt);
}

// ===========================
// Orbit Camera (orbiting around target, camera.position is kept in sync by the functions below)

typedef struct fnd_cam_orbit_camera {
    fnd_cam_camera camera;
    float          speed;       // units per second for pan and zoom
    fnd_lia_vec3   target;
    float          distance;    // at least FND_CAM_ORBIT_DISTANCE_MIN after zoom
} fnd_cam_orbit_camera;

static inline void fnd_cam__orbit_camera_sync(fnd_cam_orbit_camera* orbit_cam) {
    fnd_lia_vec3 forward = fnd_cam_camera_query_basis(orbit_cam->camera).forward;
    orbit_cam->camera.position = fnd_lia_vec3_sub(orbit_cam->target, fnd_lia_vec3_scale(forward, orbit_cam->distance));
}

// pitch_limit is clamped to [0, FND_CAM_PITCH_LIMIT_MAX]
static inline void fnd_cam_orbit_camera_rotate(fnd_cam_orbit_camera* orbit_cam, float delta_yaw, float delta_pitch, float pitch_limit) {
    fnd_cam_camera_rotate(&orbit_cam->camera, delta_yaw, delta_pitch, pitch_limit);
    fnd_cam__orbit_camera_sync(orbit_cam);
}

// moves the target in the view plane
static inline void fnd_cam_orbit_camera_pan(fnd_cam_orbit_camera* orbit_cam, float right_axis, float up_axis, float dt) {
    fnd_cam_basis b    = fnd_cam_camera_query_basis(orbit_cam->camera);
    float         step = orbit_cam->speed * dt;
    fnd_lia_vec3  pan  = fnd_lia_vec3_add(fnd_lia_vec3_scale(b.right, right_axis * step), fnd_lia_vec3_scale(b.up, up_axis * step));
    orbit_cam->target = fnd_lia_vec3_add(orbit_cam->target, pan);
    fnd_cam__orbit_camera_sync(orbit_cam);
}

// positive zoom_axis moves closer
static inline void fnd_cam_orbit_camera_zoom(fnd_cam_orbit_camera* orbit_cam, float zoom_axis, float dt) {
    orbit_cam->distance -= zoom_axis * orbit_cam->speed * dt;
    if (orbit_cam->distance < FND_CAM_ORBIT_DISTANCE_MIN) orbit_cam->distance = FND_CAM_ORBIT_DISTANCE_MIN;
    fnd_cam__orbit_camera_sync(orbit_cam);
}

// derived from target, distance and orientation, so direct field edits are honored
static inline fnd_lia_mat4 fnd_cam_orbit_camera_query_view_matrix(fnd_cam_orbit_camera orbit_cam) {
    fnd_cam_basis b   = fnd_cam_camera_query_basis(orbit_cam.camera);
    fnd_lia_vec3  eye = fnd_lia_vec3_sub(orbit_cam.target, fnd_lia_vec3_scale(b.forward, orbit_cam.distance));
    return fnd_cam__view_from_basis(eye, b.right, b.up, b.forward);
}

#endif // FUNDATIO_CAMERA_H
