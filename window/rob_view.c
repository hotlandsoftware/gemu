/* rob_view.c - the R.O.B. scene (see rob_view.h). */
#include "rob_view.h"
#include <math.h>
#include <string.h>

const float rob_view_light[3] = { 0.3f, 1.2f, 1.0f };   /* upper front, the camera's side */
const float rob_view_clear[3] = { 0.19f, 0.22f, 0.48f };

/* ── Simple column-major mat4 ────────────────────────────────────────────── */
static RobMat4 mat4_identity(void) {
    RobMat4 r = {{0}};
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
    return r;
}

RobMat4 rob_mat4_mul(RobMat4 a, RobMat4 b) {
    RobMat4 r = {{0}};
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++)
            for (int k = 0; k < 4; k++)
                r.m[col*4+row] += a.m[k*4+row] * b.m[col*4+k];
    return r;
}

static RobMat4 mat4_translate(float x, float y, float z) {
    RobMat4 r = mat4_identity();
    r.m[12] = x; r.m[13] = y; r.m[14] = z;
    return r;
}

static RobMat4 mat4_rotate_y(float angle) {
    float c = cosf(angle), s = sinf(angle);
    RobMat4 r = mat4_identity();
    r.m[0] = c;  r.m[2] = -s;
    r.m[8] = s;  r.m[10] = c;
    return r;
}

static RobMat4 mat4_rotate_z(float angle) {
    float c = cosf(angle), s = sinf(angle);
    RobMat4 r = mat4_identity();
    r.m[0] = c;  r.m[1] = s;
    r.m[4] = -s; r.m[5] = c;
    return r;
}

static RobMat4 mat4_scale(float x, float y, float z) {
    RobMat4 r = mat4_identity();
    r.m[0] = x; r.m[5] = y; r.m[10] = z;
    return r;
}

static RobMat4 mat4_perspective(float fovy_rad, float aspect, float n, float f) {
    float t = 1.0f / tanf(fovy_rad * 0.5f);
    RobMat4 r = {{0}};
    r.m[0]  = t / aspect;
    r.m[5]  = t;
    r.m[10] = (f + n) / (n - f);
    r.m[11] = -1.0f;
    r.m[14] = 2.0f * f * n / (n - f);
    return r;
}

static RobMat4 mat4_lookat(float ex, float ey, float ez,
                        float cx, float cy, float cz) {
    float ux = 0, uy = 1, uz = 0;
    float fx = cx-ex, fy = cy-ey, fz = cz-ez;
    float fn = sqrtf(fx*fx + fy*fy + fz*fz);
    fx /= fn; fy /= fn; fz /= fn;
    float rx = fy*uz - fz*uy, ry = fz*ux - fx*uz, rz = fx*uy - fy*ux;
    float rn = sqrtf(rx*rx + ry*ry + rz*rz);
    rx /= rn; ry /= rn; rz /= rn;
    float vx = ry*fz - rz*fy, vy = rz*fx - rx*fz, vz = rx*fy - ry*fx;
    RobMat4 m = {{0}};
    m.m[0]  = rx;  m.m[1]  = vx;  m.m[2]  = -fx;  m.m[3]  = 0;
    m.m[4]  = ry;  m.m[5]  = vy;  m.m[6]  = -fy;  m.m[7]  = 0;
    m.m[8]  = rz;  m.m[9]  = vz;  m.m[10] = -fz;  m.m[11] = 0;
    m.m[12] = -(rx*ex + ry*ey + rz*ez);
    m.m[13] = -(vx*ex + vy*ey + vz*ez);
    m.m[14] =  (fx*ex + fy*ey + fz*ez);
    m.m[15] = 1.0f;
    return m;
}

/* ── Gyro cylinder geometry (unit radius, unit height) ───────────────────── */
void rob_view_cylinder(float verts[ROB_CYL_VERTS * 6], unsigned idx[ROB_CYL_IDX]) {
    for (int i = 0; i <= ROB_CYL_SEGMENTS; i++) {
        float a = (float)i * (2.0f * 3.14159265f / ROB_CYL_SEGMENTS);
        float x = cosf(a), z = sinf(a);
        int v = i * 36;

        /* side bottom, side top */
        verts[v +  0] = x; verts[v +  1] = -0.5f; verts[v +  2] = z;
        verts[v +  3] = x; verts[v +  4] =  0.0f; verts[v +  5] = z;
        verts[v +  6] = x; verts[v +  7] =  0.5f; verts[v +  8] = z;
        verts[v +  9] = x; verts[v + 10] =  0.0f; verts[v + 11] = z;

        /* top rim, top center */
        verts[v + 12] = x; verts[v + 13] =  0.5f; verts[v + 14] = z;
        verts[v + 15] = 0; verts[v + 16] =  1.0f; verts[v + 17] = 0;
        verts[v + 18] = 0; verts[v + 19] =  0.5f; verts[v + 20] = 0;
        verts[v + 21] = 0; verts[v + 22] =  1.0f; verts[v + 23] = 0;

        /* bottom rim, bottom center */
        verts[v + 24] = x; verts[v + 25] = -0.5f; verts[v + 26] = z;
        verts[v + 27] = 0; verts[v + 28] = -1.0f; verts[v + 29] = 0;
        verts[v + 30] = 0; verts[v + 31] = -0.5f; verts[v + 32] = 0;
        verts[v + 33] = 0; verts[v + 34] = -1.0f; verts[v + 35] = 0;
    }

    for (int i = 0; i < ROB_CYL_SEGMENTS; i++) {
        unsigned side0 = (unsigned)i * 6;
        unsigned side1 = side0 + 6;
        unsigned top0 = side0 + 2, top1 = side1 + 2;
        unsigned bot0 = side0 + 4, bot1 = side1 + 4;
        unsigned top_center = side0 + 3;
        unsigned bot_center = side0 + 5;
        int k = i * 12;

        idx[k +  0] = side0;     idx[k +  1] = side1;     idx[k +  2] = side1 + 1;
        idx[k +  3] = side0;     idx[k +  4] = side1 + 1; idx[k +  5] = side0 + 1;
        idx[k +  6] = top_center; idx[k +  7] = top0;      idx[k +  8] = top1;
        idx[k +  9] = bot_center; idx[k + 10] = bot1;      idx[k + 11] = bot0;
    }
}

typedef struct {
    float x, z;
} RobColumnPos;

/* Positions copied from rob-code/Robert-Godot/RobotScene.tscn and
 * RobotVisual.cs.  Column order is ROB_COL_SPINNER, B, A, TRAY1, TRAY2. */
static const RobColumnPos GYRO_COL_POS[5] = {
    {-0.065f, -0.11258f},
    { 0.065f, -0.11258f},
    { 0.130f,  0.00000f},
    { 0.065f,  0.11258f},
    {-0.065f,  0.11258f},
};

const float rob_box_verts[ROB_BOX_VERTS * 6] = {
    -0.5f,-0.5f,-0.5f, 0,-1,0,  0.5f,-0.5f,-0.5f, 0,-1,0,
     0.5f,-0.5f, 0.5f, 0,-1,0, -0.5f,-0.5f, 0.5f, 0,-1,0,
    -0.5f, 0.5f,-0.5f, 0, 1,0,  0.5f, 0.5f,-0.5f, 0, 1,0,
     0.5f, 0.5f, 0.5f, 0, 1,0, -0.5f, 0.5f, 0.5f, 0, 1,0,
    -0.5f,-0.5f, 0.5f, 0,0, 1,  0.5f,-0.5f, 0.5f, 0,0, 1,
     0.5f, 0.5f, 0.5f, 0,0, 1, -0.5f, 0.5f, 0.5f, 0,0, 1,
     0.5f,-0.5f,-0.5f, 0,0,-1, -0.5f,-0.5f,-0.5f, 0,0,-1,
    -0.5f, 0.5f,-0.5f, 0,0,-1,  0.5f, 0.5f,-0.5f, 0,0,-1,
     0.5f,-0.5f, 0.5f, 1,0,0,   0.5f,-0.5f,-0.5f, 1,0,0,
     0.5f, 0.5f,-0.5f, 1,0,0,   0.5f, 0.5f, 0.5f, 1,0,0,
    -0.5f,-0.5f,-0.5f,-1,0,0,  -0.5f,-0.5f, 0.5f,-1,0,0,
    -0.5f, 0.5f, 0.5f,-1,0,0,  -0.5f, 0.5f,-0.5f,-1,0,0,
};

const unsigned rob_box_idx[ROB_BOX_IDX] = {
     0,1,2, 0,2,3,   4,5,6, 4,6,7,   8,9,10, 8,10,11,
    12,13,14,12,14,15, 16,17,18,16,18,19, 20,21,22,20,22,23,
};

static int arm_step_to_column_for_view(int arm_step) {
    switch (arm_step) {
        case  0: return ROB_COL_A_BTN;
        case  1: return ROB_COL_B_BTN;
        case  2: return ROB_COL_SPINNER;
        case 10: return ROB_COL_TRAY2;
        case 11: return ROB_COL_TRAY1;
        default: return ROB_COL_NONE;
    }
}

static float arm_step_to_angle_for_view(int arm_step) {
    int col = arm_step_to_column_for_view(arm_step);
    if (col != ROB_COL_NONE)
        return -((float)col - 2.0f) * (3.14159265f / 3.0f);
    return (float)arm_step * (2.0f * 3.14159265f / ROB_ARM_STEPS);
}

static float arm_pos_to_angle_for_view(float arm_pos) {
    int a = (int)floorf(arm_pos);
    float t = arm_pos - (float)a;
    if (a < 0) a = 0;
    int b = (a + 1) % ROB_ARM_STEPS;
    float aa = arm_step_to_angle_for_view(a);
    float bb = arm_step_to_angle_for_view(b);
    float d = bb - aa;
    if (d > 3.14159265f)
        d -= 2.0f * 3.14159265f;
    if (d < -3.14159265f)
        d += 2.0f * 3.14159265f;
    return aa + d * t;
}

static void arm_pos_to_gyro_pos(float arm_pos, float *x, float *z) {
    int a = (int)floorf(arm_pos);
    float t = arm_pos - (float)a;
    if (a < 0) a = 0;
    int b = (a + 1) % ROB_ARM_STEPS;
    int ca = arm_step_to_column_for_view(a);
    int cb = arm_step_to_column_for_view(b);
    if (ca >= 0 && ca < 5 && cb >= 0 && cb < 5) {
        *x = GYRO_COL_POS[ca].x + (GYRO_COL_POS[cb].x - GYRO_COL_POS[ca].x) * t;
        *z = GYRO_COL_POS[ca].z + (GYRO_COL_POS[cb].z - GYRO_COL_POS[ca].z) * t;
    } else {
        float ang = arm_pos_to_angle_for_view(arm_pos);
        *x = 0.13f * cosf(ang);
        *z = -0.13f * sinf(ang);
    }
}

/* ── Meshes ──────────────────────────────────────────────────────────────── */
void rob_view_mesh_setup(RobViewMesh *rm, const char *name, bool famicom_skin,
                         float tx, float ty, float tz) {
    if (strcmp(name, "Base and Head") == 0 ||
        strcmp(name, "Shoulders") == 0) {
        if (famicom_skin) {
            rm->color[0] = 0.88f; rm->color[1] = 0.84f; rm->color[2] = 0.76f;
        } else {
            rm->color[0] = 0.68f; rm->color[1] = 0.68f; rm->color[2] = 0.68f;
        }
    } else if (strcmp(name, "Spine") == 0) {
        rm->color[0] = 0.08f; rm->color[1] = 0.08f; rm->color[2] = 0.08f;
    } else if (strcmp(name, "Arms") == 0 ||
               strcmp(name, "Arms.001") == 0) {
        if (famicom_skin) {
            rm->color[0] = 0.62f; rm->color[1] = 0.03f; rm->color[2] = 0.02f;
        } else {
            rm->color[0] = 0.36f; rm->color[1] = 0.36f; rm->color[2] = 0.34f;
        }
    }
    rm->base[0] = tx; rm->base[1] = ty; rm->base[2] = tz;

    /* Classify by node name.
     * Only the gripper fingers move (height + rotation + open/close).
     * The body (Spine, Shoulders, Base, Head) is completely fixed. */
    if (strcmp(name, "Arms") == 0)          rm->arm_idx = 0;
    else if (strcmp(name, "Arms.001") == 0) rm->arm_idx = 1;
    else                                    rm->arm_idx = -1;
}

/* ── Camera ──────────────────────────────────────────────────────────────── */
void rob_view_camera_init(RobCamera *c) {
    /* Initial orbit matching the old hardcoded lookat:
     *   eye=(0.14,0.26,0.52) target=(0.04,0.09,0.00)
     *   offset=(0.10,0.17,0.52), dist≈0.556, yaw≈0.190 rad, pitch≈0.311 rad */
    c->yaw   = 0.7854f;
    c->pitch = 0.6155f;
    c->dist  = 0.56f;
}

void rob_view_camera_drag(RobCamera *c, int dx, int dy) {
    c->yaw   -= (float)dx * 0.01f;
    c->pitch -= (float)dy * 0.01f;
    if (c->pitch >  1.50f) c->pitch =  1.50f;
    if (c->pitch < -1.50f) c->pitch = -1.50f;
}

void rob_view_camera_wheel(RobCamera *c, float y) {
    c->dist -= y * 0.05f;
    if (c->dist < 0.10f) c->dist = 0.10f;
    if (c->dist > 3.00f) c->dist = 3.00f;
}

RobMat4 rob_view_pv(const RobCamera *c) {
    float aspect = (float)ROB_VIEW_W / ROB_VIEW_H;
    RobMat4 proj = mat4_perspective(0.7854f /* 45° */, aspect, 0.01f, 10.0f);
    /* Orbit camera: spherical coords around ROB's centre */
    const float tx = 0.04f, ty = 0.09f, tz = 0.00f;
    float ex = tx + c->dist * cosf(c->pitch) * sinf(c->yaw);
    float ey = ty + c->dist * sinf(c->pitch);
    float ez = tz + c->dist * cosf(c->pitch) * cosf(c->yaw);
    RobMat4 view = mat4_lookat(ex, ey, ez, tx, ty, tz);
    return rob_mat4_mul(proj, view);
}

/* ── The scene ───────────────────────────────────────────────────────────── */
static void draw_cylinder(RobDrawFn *draw, void *ud, float x, float y, float z,
                          float radius, float height, const float color[3]) {
    RobMat4 model = rob_mat4_mul(mat4_translate(x, y, z),
                                 mat4_scale(radius, height, radius));
    draw(ud, ROB_DRAW_CYLINDER, -1, &model, color);
}

static void draw_disc_x(RobDrawFn *draw, void *ud, float x, float y, float z,
                        float radius, float thickness, const float color[3]) {
    RobMat4 model = rob_mat4_mul(mat4_translate(x, y, z),
                                 rob_mat4_mul(mat4_rotate_z(1.57079633f),
                                              mat4_scale(radius, thickness, radius)));
    draw(ud, ROB_DRAW_CYLINDER, -1, &model, color);
}

static void draw_box(RobDrawFn *draw, void *ud, float x, float y, float z,
                     float sx, float sy, float sz, float angle_y,
                     const float color[3]) {
    RobMat4 model = rob_mat4_mul(mat4_translate(x, y, z),
                                 rob_mat4_mul(mat4_rotate_y(angle_y), mat4_scale(sx, sy, sz)));
    draw(ud, ROB_DRAW_BOX, -1, &model, color);
}

void rob_view_draw(const RobState *rob, const RobViewMesh *meshes, int n_meshes,
                   RobDrawFn *draw, void *ud) {
    /* Vertical offset: 5 height steps × 14mm = 70mm total travel (matches reference) */
    float vert_off = rob->arm_height_pos * 0.014f;

    for (int i = 0; i < n_meshes; i++) {
        const RobViewMesh *rm = &meshes[i];

        RobMat4 model = mat4_translate(rm->base[0],
                                       rm->base[1] + (rm->arm_idx >= 0 ? vert_off : 0.0f),
                                       rm->base[2]);

        if (rm->arm_idx >= 0) {
            /* Both gripper fingers rotate together as one arm assembly */
            float angle = arm_pos_to_angle_for_view(rob->arm_pos);
            RobMat4 rot = mat4_rotate_y(angle);
            model = rob_mat4_mul(model, rot);

            /* Gripper open/close: rotate each finger inward around Y.
             * Actual tip vertex: x=0.149, z=±0.020. To bring z→0:
             * θ = atan(0.020/0.149) ≈ 0.133 rad ≈ 7.6°.
             * The old 0.436 rad used the bounding-box extent (z=±0.075) which
             * is the arm BASE, not the tip - that triple-overshot and crossed. */
            float close_ang = -0.070f + (1.0f - rob->hands_open_pos) * 0.203f;
            /* arm_idx 0 is at −Z: closing needs a negative Y rotation (moves −z toward 0).
             * arm_idx 1 is at +Z: closing needs a positive Y rotation (moves +z toward 0). */
            float fdir = (rm->arm_idx == 0) ? -1.0f : 1.0f;
            model = rob_mat4_mul(model, mat4_rotate_y(fdir * close_ang));
        }

        draw(ud, ROB_DRAW_MESH, i, &model, rm->color);
    }

    static const float prop_black[3]   = {0.01f, 0.01f, 0.01f};
    static const float prop_grey[3]    = {0.58f, 0.58f, 0.60f};
    static const float prop_red[3]     = {0.86f, 0.05f, 0.03f};
    static const float prop_blue[3]    = {0.05f, 0.08f, 0.92f};
    static const float prop_led[3]     = {1.00f, 0.00f, 0.00f};

    draw_box(draw, ud, -0.065f, 0.041605383f, -0.11258f,
             0.034f, 0.028f, 0.034f, -2.0943951f, prop_grey);

    /* ROB.gltf does not include the Godot head texture, so add simple eyes
     * on the head front as a visual reference. */
    draw_disc_x(draw, ud, 0.050f, 0.220f, -0.025f, 0.016f, 0.002f, prop_black);
    draw_disc_x(draw, ud, 0.050f, 0.220f,  0.025f, 0.016f, 0.002f, prop_black);
    draw_cylinder(draw, ud, -0.065f, 0.086f, -0.11258f,
                  0.025f, 0.006f, prop_grey);
    draw_cylinder(draw, ud, 0.130f, 0.0525f, 0.0f,
                  0.018f, 0.016f, prop_blue);
    draw_cylinder(draw, ud, 0.065f, 0.0525f, -0.11258f,
                  0.018f, 0.016f, prop_red);
    draw_cylinder(draw, ud, 0.065f, 0.058f, 0.11258f,
                  0.020f, 0.016f, prop_black);
    draw_cylinder(draw, ud, -0.065f, 0.058f, 0.11258f,
                  0.020f, 0.016f, prop_black);
    draw_cylinder(draw, ud, 0.029232476f, 0.24207518f, 0.0f,
                  0.004f, 0.004f, prop_led);

    /* Draw gyros as simple cylinder assemblies.
     * Held gyro tracks the current arm position; resting gyros sit at their
     * column's visual position from RobotVisual.cs.  The simulator logic treats
     * tray/button pickup as height 0, but the Godot mesh origin sits at y=0.086. */
    static const float gyro_rim[3]        = {0.95f, 0.95f, 0.95f};
    static const float gyro_top[3]        = {0.90f, 0.02f, 0.02f};
    static const float gyro_black[3]      = {0.01f, 0.01f, 0.01f};
    static const float gyro_topple[3]     = {0.55f, 0.55f, 0.55f};
    const float gyro_base_y = 0.086f;
    const float held_gyro_y = 0.03813508f + 0.11586492f - 0.012f;

    for (int i = 0; i < ROB_GYRO_COUNT; i++) {
        const RobGyroState *g = &rob->gyros[i];
        float gx, gy, gz;
        const float *top_col = gyro_top;

        if (i == rob->held_gyro) {
            arm_pos_to_gyro_pos(rob->arm_pos, &gx, &gz);
            gy = held_gyro_y + rob->arm_height_pos * 0.014f;
            top_col = gyro_top;
        } else if (g->toppled) {
            /* Toppled: stay at last column, drop to floor height */
            gx = GYRO_COL_POS[g->column].x;
            gy = gyro_base_y;
            gz = GYRO_COL_POS[g->column].z;
            top_col = gyro_topple;
        } else {
            int rest_h = (g->column == ROB_COL_SPINNER) ? 3 : 0;
            gx = GYRO_COL_POS[g->column].x;
            gy = gyro_base_y + (float)rest_h * 0.014f;
            gz = GYRO_COL_POS[g->column].z;
        }

        const struct {
            float dy, radius, height;
            const float *color;
        } parts[] = {
            {0.000f, 0.022f, 0.005f, gyro_rim},
            {0.004f, 0.018f, 0.003f, top_col},
            {0.018f, 0.0025f, 0.022f, gyro_rim},
            {0.032f, 0.010f, 0.005f, gyro_black},
        };

        for (unsigned p = 0; p < sizeof parts / sizeof parts[0]; p++)
            draw_cylinder(draw, ud, gx, gy + parts[p].dy, gz,
                          parts[p].radius, parts[p].height, parts[p].color);
    }

}
