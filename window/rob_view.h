/*
 * rob_view.h - the R.O.B. scene, for the windows that draw it: the camera,
 * the parts' places and colours from RobState, and the shapes besides the
 * model (the gyros, the trays, the eyes).  rob_window.c draws it with
 * OpenGL; rob_window_win32.c with its own rasterizer into a GDI window.
 */
#pragma once
#include "input/rob.h"
#include <stdbool.h>

#define ROB_VIEW_W 360
#define ROB_VIEW_H 480
#define ROB_CYL_SEGMENTS 32
#define ROB_CYL_VERTS ((ROB_CYL_SEGMENTS + 1) * 6)
#define ROB_CYL_IDX (ROB_CYL_SEGMENTS * 12)
#define ROB_BOX_VERTS 24
#define ROB_BOX_IDX 36

/* Column-major, as OpenGL takes it. */
typedef struct { float m[16]; } RobMat4;
RobMat4 rob_mat4_mul(RobMat4 a, RobMat4 b);

/* The light (from the upper front) and the background. */
extern const float rob_view_light[3];
extern const float rob_view_clear[3];

/* The shapes: [x y z nx ny nz] vertices and triangles.  The cylinder is
 * unit radius and height around the origin; the box a unit cube. */
void rob_view_cylinder(float verts[ROB_CYL_VERTS * 6], unsigned idx[ROB_CYL_IDX]);
extern const float    rob_box_verts[ROB_BOX_VERTS * 6];
extern const unsigned rob_box_idx[ROB_BOX_IDX];

/* One mesh of ROB.gltf: its node's translation, its colour (the
 * material's, until rob_view_mesh_setup), and which gripper finger it is. */
typedef struct {
    float base[3];
    float color[3];
    int   arm_idx;       /* 0 left, 1 right, -1 fixed */
} RobViewMesh;

/* Set a mesh up from its glTF node's name and translation: the colours of
 * the body and the arms (grey, or a Famicom's cream and red). */
void rob_view_mesh_setup(RobViewMesh *m, const char *node_name, bool famicom_skin,
                         float tx, float ty, float tz);

/* The camera orbits ROB's middle: drag to turn it, the wheel to come near. */
typedef struct { float yaw, pitch, dist; } RobCamera;
void    rob_view_camera_init(RobCamera *c);
void    rob_view_camera_drag(RobCamera *c, int dx, int dy);
void    rob_view_camera_wheel(RobCamera *c, float y);
RobMat4 rob_view_pv(const RobCamera *c);     /* projection * view */

/* The scene for this frame, one shape at a time, in drawing order. */
enum { ROB_DRAW_MESH, ROB_DRAW_CYLINDER, ROB_DRAW_BOX };
typedef void RobDrawFn(void *ud, int kind, int mesh, const RobMat4 *model,
                       const float color[3]);
void rob_view_draw(const RobState *rob, const RobViewMesh *meshes, int n_meshes,
                   RobDrawFn *draw, void *ud);
