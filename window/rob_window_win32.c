/*
 * rob_window_win32.c - the R.O.B. window on Windows: no OpenGL or assimp.
 * ROB.gltf is read with cJSON and drawn by a small rasterizer, with the
 * GL window's lighting worked out per pixel, into a GDI window.  The scene
 * (the camera, the parts, the gyros) is rob_view.c's, as for the GL one.
 *
 * Drag with the left button to turn the camera, the wheel to come near.
 */
#include "rob_window.h"
#include "rob_view.h"
#include "gemu/gemu_display.h"
#include "cJSON.h"
#include <windows.h>
#include <windowsx.h>
#include "gemu/win32_compat.h"   /* the W calls on 95/98/ME */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RW ROB_VIEW_W
#define RH ROB_VIEW_H
#define ROB_MAX_MESHES 16
#define ROB_CLASS L"GemuRob"

/* A shape: [x y z nx ny nz] vertices and triangles. */
typedef struct {
    float    *v;
    unsigned *idx;
    int       nv, ni;
} Shape;

struct RobWindow {
    HWND        hwnd;
    uint32_t   *pix;                    /* 0x00RRGGBB, top row first */
    float      *depth;
    Shape       mesh[ROB_MAX_MESHES];
    RobViewMesh view[ROB_MAX_MESHES];
    int         n_meshes;
    Shape       cyl, box;
    RobCamera   cam;
    RobMat4     pv;
    float       light[3];               /* normalised */
    bool        famicom_skin;
    bool        dragging;
    bool        close_requested;
    POINT       last;
};

/* ── ROB.gltf ────────────────────────────────────────────────────────────── */

static char *read_file(const wchar_t *path, size_t *len) {
    FILE *f = _wfopen(path, L"rb");
    if (!f) return NULL;
    char *buf = NULL;
    long n;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0 &&
        (buf = malloc((size_t)n + 1)) && fread(buf, 1, (size_t)n, f) == (size_t)n) {
        buf[n] = 0;
        *len = (size_t)n;
    } else {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    return buf;
}

static int json_int(const cJSON *o, const char *key, int def) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? v->valueint : def;
}

typedef struct {
    cJSON *json;
    const uint8_t *bin;
    size_t bin_len;
} Gltf;

/* An accessor's elements: where they start, how far apart, how many. */
typedef struct {
    const uint8_t *p;
    size_t stride;
    int count, comp;    /* comp: the glTF componentType */
} Acc;

static bool accessor(const Gltf *g, int i, int ncomp, Acc *a) {
    const cJSON *acc = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(g->json, "accessors"), i);
    if (!acc) return false;
    const cJSON *bv = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(g->json, "bufferViews"),
                                         json_int(acc, "bufferView", -1));
    if (!bv || json_int(bv, "buffer", 0) != 0) return false;
    a->comp  = json_int(acc, "componentType", 0);
    a->count = json_int(acc, "count", 0);
    size_t csize = a->comp == 5126 || a->comp == 5125 ? 4 : a->comp == 5123 ? 2
                 : a->comp == 5121 ? 1 : 0;
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(acc, "type");
    int n = cJSON_IsString(type) && !strcmp(type->valuestring, "VEC3") ? 3
          : cJSON_IsString(type) && !strcmp(type->valuestring, "SCALAR") ? 1 : 0;
    if (!csize || n != ncomp || a->count <= 0) return false;
    size_t off = (size_t)json_int(bv, "byteOffset", 0) + (size_t)json_int(acc, "byteOffset", 0);
    a->stride = (size_t)json_int(bv, "byteStride", 0);
    if (!a->stride) a->stride = csize * (size_t)n;
    size_t end = off + a->stride * (size_t)(a->count - 1) + csize * (size_t)n;
    if (end > g->bin_len || end > (size_t)json_int(bv, "byteOffset", 0) + (size_t)json_int(bv, "byteLength", 0))
        return false;
    a->p = g->bin + off;
    return true;
}

static float acc_float(const Acc *a, int i, int c) {
    float f;
    memcpy(&f, a->p + a->stride * (size_t)i + 4 * (size_t)c, 4);
    return f;
}

static unsigned acc_index(const Acc *a, int i) {
    const uint8_t *p = a->p + a->stride * (size_t)i;
    if (a->comp == 5121) return p[0];
    if (a->comp == 5123) return (unsigned)(p[0] | p[1] << 8);
    return (unsigned)(p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24);
}

/* One primitive of a node's mesh into the next Shape. */
static void load_primitive(RobWindow *w, const Gltf *g, const cJSON *prim, const char *name,
                           float tx, float ty, float tz) {
    if (w->n_meshes >= ROB_MAX_MESHES || json_int(prim, "mode", 4) != 4) return;
    const cJSON *attrs = cJSON_GetObjectItemCaseSensitive(prim, "attributes");
    Acc pos, nrm, idx;
    if (!accessor(g, json_int(attrs, "POSITION", -1), 3, &pos) || pos.comp != 5126) return;
    bool has_n = accessor(g, json_int(attrs, "NORMAL", -1), 3, &nrm) && nrm.comp == 5126 &&
                 nrm.count == pos.count;
    int ii = json_int(prim, "indices", -1);
    bool has_i = ii >= 0;
    if (has_i && (!accessor(g, ii, 1, &idx) || idx.comp == 5126)) return;
    int ni = has_i ? idx.count : pos.count;
    if (ni % 3) return;

    Shape *s = &w->mesh[w->n_meshes];
    s->v   = malloc((size_t)pos.count * 6 * sizeof *s->v);
    s->idx = malloc((size_t)ni * sizeof *s->idx);
    if (!s->v || !s->idx) { free(s->v); free(s->idx); s->v = NULL; s->idx = NULL; return; }
    for (int i = 0; i < pos.count; i++)
        for (int c = 0; c < 3; c++) {
            s->v[i * 6 + c]     = acc_float(&pos, i, c);
            s->v[i * 6 + 3 + c] = has_n ? acc_float(&nrm, i, c) : c == 1 ? 1.0f : 0.0f;
        }
    for (int i = 0; i < ni; i++) {
        unsigned k = has_i ? acc_index(&idx, i) : (unsigned)i;
        s->idx[i] = k < (unsigned)pos.count ? k : 0;
    }
    s->nv = pos.count;
    s->ni = ni;

    /* the material's base colour, until rob_view_mesh_setup names it */
    RobViewMesh *vm = &w->view[w->n_meshes++];
    vm->color[0] = vm->color[1] = vm->color[2] = 1.0f;
    const cJSON *mat = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(g->json, "materials"),
                                          json_int(prim, "material", -1));
    const cJSON *pbr = cJSON_GetObjectItemCaseSensitive(mat, "pbrMetallicRoughness");
    const cJSON *bc  = cJSON_GetObjectItemCaseSensitive(pbr, "baseColorFactor");
    for (int c = 0; c < 3 && cJSON_GetArraySize(bc) >= 3; c++)
        vm->color[c] = (float)cJSON_GetArrayItem(bc, c)->valuedouble;
    rob_view_mesh_setup(vm, name, w->famicom_skin, tx, ty, tz);
}

/* A node and its children, as the GL window's assimp walk takes them. */
static void load_node(RobWindow *w, const Gltf *g, int ni, int depth) {
    const cJSON *node = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(g->json, "nodes"), ni);
    if (!node || depth > 16) return;
    const cJSON *jn = cJSON_GetObjectItemCaseSensitive(node, "name");
    const char *name = cJSON_IsString(jn) ? jn->valuestring : "";
    float t[3] = { 0, 0, 0 };
    const cJSON *tr = cJSON_GetObjectItemCaseSensitive(node, "translation");
    for (int c = 0; c < 3 && cJSON_GetArraySize(tr) >= 3; c++)
        t[c] = (float)cJSON_GetArrayItem(tr, c)->valuedouble;
    const cJSON *mesh = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(g->json, "meshes"),
                                           json_int(node, "mesh", -1));
    const cJSON *prim;
    cJSON_ArrayForEach(prim, cJSON_GetObjectItemCaseSensitive(mesh, "primitives"))
        load_primitive(w, g, prim, name, t[0], t[1], t[2]);
    const cJSON *child;
    cJSON_ArrayForEach(child, cJSON_GetObjectItemCaseSensitive(node, "children"))
        if (cJSON_IsNumber(child)) load_node(w, g, child->valueint, depth + 1);
}

/* dir\ROB.gltf and the buffer it names beside it. */
static bool load_model(RobWindow *w, const wchar_t *dir) {
    wchar_t path[MAX_PATH * 2];
    _snwprintf(path, MAX_PATH * 2, L"%ls\\ROB.gltf", dir);
    path[MAX_PATH * 2 - 1] = 0;
    size_t jlen, blen = 0;
    char *text = read_file(path, &jlen);
    if (!text) return false;
    Gltf g = { cJSON_Parse(text), NULL, 0 };
    free(text);
    if (!g.json) {
        fprintf(stderr, "rob: %ls: not JSON\n", path);
        return false;
    }
    char *bin = NULL;
    const cJSON *uri = cJSON_GetObjectItemCaseSensitive(
        cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(g.json, "buffers"), 0), "uri");
    if (cJSON_IsString(uri) && !strchr(uri->valuestring, ':')) {
        wchar_t wuri[MAX_PATH];
        if (MultiByteToWideChar(CP_UTF8, 0, uri->valuestring, -1, wuri, MAX_PATH)) {
            _snwprintf(path, MAX_PATH * 2, L"%ls\\%ls", dir, wuri);
            path[MAX_PATH * 2 - 1] = 0;
            bin = read_file(path, &blen);
        }
    }
    if (!bin) {
        fprintf(stderr, "rob: %ls: its buffer isn't there\n", dir);
        cJSON_Delete(g.json);
        return false;
    }
    g.bin = (const uint8_t *)bin;
    g.bin_len = blen;
    const cJSON *scenes = cJSON_GetObjectItemCaseSensitive(g.json, "scenes");
    const cJSON *scene = cJSON_GetArrayItem(scenes, json_int(g.json, "scene", 0));
    const cJSON *n;
    cJSON_ArrayForEach(n, cJSON_GetObjectItemCaseSensitive(scene, "nodes"))
        if (cJSON_IsNumber(n)) load_node(w, &g, n->valueint, 0);
    free(bin);
    cJSON_Delete(g.json);
    return w->n_meshes > 0;
}

/* model_dir from the working directory, or beside gemu.exe. */
static void find_model(RobWindow *w, const char *model_dir) {
    wchar_t rel[MAX_PATH], dir[MAX_PATH * 2];
    if (!MultiByteToWideChar(CP_UTF8, 0, model_dir, -1, rel, MAX_PATH)) return;
    for (wchar_t *p = rel; *p; p++)
        if (*p == L'/') *p = L'\\';
    if (load_model(w, rel)) return;
    DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        wchar_t *slash = wcsrchr(dir, L'\\');
        if (slash) {
            _snwprintf(slash + 1, MAX_PATH, L"%ls", rel);
            dir[MAX_PATH * 2 - 1] = 0;
            if (load_model(w, dir)) return;
        }
    }
    fprintf(stderr, "rob: %s/ROB.gltf: can't read it (here or beside gemu.exe)\n", model_dir);
}

/* ── Rasterizer ──────────────────────────────────────────────────────────── */

typedef struct { float x, y, z, w, n[3]; } ClipV;   /* clip space; the normal */

static void fill_triangle(RobWindow *rw, const ClipV *a, const ClipV *b, const ClipV *c,
                          const float color[3]) {
    const ClipV *v[3] = { a, b, c };
    float sx[3], sy[3], sz[3], iw[3];
    for (int i = 0; i < 3; i++) {
        iw[i] = 1.0f / v[i]->w;
        sx[i] = (v[i]->x * iw[i] * 0.5f + 0.5f) * RW;
        sy[i] = (0.5f - v[i]->y * iw[i] * 0.5f) * RH;
        sz[i] = v[i]->z * iw[i];
    }
    float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0]);
    if (area == 0.0f || !isfinite(area)) return;
    float minx = fminf(sx[0], fminf(sx[1], sx[2])), maxx = fmaxf(sx[0], fmaxf(sx[1], sx[2]));
    float miny = fminf(sy[0], fminf(sy[1], sy[2])), maxy = fmaxf(sy[0], fmaxf(sy[1], sy[2]));
    int x0 = minx < 0 ? 0 : (int)minx, x1 = maxx > RW - 1 ? RW - 1 : (int)maxx;
    int y0 = miny < 0 ? 0 : (int)miny, y1 = maxy > RH - 1 ? RH - 1 : (int)maxy;
    if (x0 > x1 || y0 > y1) return;
    float inv = 1.0f / area;
    for (int y = y0; y <= y1; y++) {
        float py = (float)y + 0.5f;
        uint32_t *prow = rw->pix + (size_t)y * RW;
        float *zrow = rw->depth + (size_t)y * RW;
        for (int x = x0; x <= x1; x++) {
            float px = (float)x + 0.5f;
            /* barycentric weights: each the opposite edge's share */
            float w0 = ((sx[1] - px) * (sy[2] - py) - (sy[1] - py) * (sx[2] - px)) * inv;
            float w1 = ((sx[2] - px) * (sy[0] - py) - (sy[2] - py) * (sx[0] - px)) * inv;
            float w2 = 1.0f - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            float z = w0 * sz[0] + w1 * sz[1] + w2 * sz[2];
            if (z < -1.0f || z > 1.0f || z >= zrow[x]) continue;
            zrow[x] = z;
            /* the normal, perspective-correct */
            float p0 = w0 * iw[0], p1 = w1 * iw[1], p2 = w2 * iw[2];
            float nx = p0 * a->n[0] + p1 * b->n[0] + p2 * c->n[0];
            float ny = p0 * a->n[1] + p1 * b->n[1] + p2 * c->n[1];
            float nz = p0 * a->n[2] + p1 * b->n[2] + p2 * c->n[2];
            float len = sqrtf(nx * nx + ny * ny + nz * nz);
            float d = len > 0 ? (nx * rw->light[0] + ny * rw->light[1] + nz * rw->light[2]) / len : 0;
            float k = 0.25f + 0.75f * (d > 0 ? d : 0);
            uint32_t rgb = 0;
            for (int ch = 0; ch < 3; ch++) {
                float f = color[ch] * k;
                int q = (int)((f > 1.0f ? 1.0f : f) * 255.0f + 0.5f);
                rgb = rgb << 8 | (uint32_t)q;
            }
            prow[x] = rgb;
        }
    }
}

/* Where the edge a-b crosses the near plane (z = -w). */
static ClipV clip_near(const ClipV *a, const ClipV *b) {
    float da = a->z + a->w, db = b->z + b->w, t = da / (da - db);
    ClipV r = {
        a->x + (b->x - a->x) * t, a->y + (b->y - a->y) * t,
        a->z + (b->z - a->z) * t, a->w + (b->w - a->w) * t,
        { a->n[0] + (b->n[0] - a->n[0]) * t, a->n[1] + (b->n[1] - a->n[1]) * t,
          a->n[2] + (b->n[2] - a->n[2]) * t },
    };
    return r;
}

static void draw_shape(RobWindow *rw, const Shape *s, const RobMat4 *model,
                       const float color[3]) {
    RobMat4 mvp = rob_mat4_mul(rw->pv, *model);
    const float *m = mvp.m, *mm = model->m;
    ClipV *cv = malloc((size_t)s->nv * sizeof *cv);
    if (!cv) return;
    for (int i = 0; i < s->nv; i++) {
        const float *p = s->v + i * 6, *n = p + 3;
        cv[i].x = m[0] * p[0] + m[4] * p[1] + m[8]  * p[2] + m[12];
        cv[i].y = m[1] * p[0] + m[5] * p[1] + m[9]  * p[2] + m[13];
        cv[i].z = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14];
        cv[i].w = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15];
        /* mat3(model) * normal, normalised, as the vertex shader does */
        float nx = mm[0] * n[0] + mm[4] * n[1] + mm[8]  * n[2];
        float ny = mm[1] * n[0] + mm[5] * n[1] + mm[9]  * n[2];
        float nz = mm[2] * n[0] + mm[6] * n[1] + mm[10] * n[2];
        float len = sqrtf(nx * nx + ny * ny + nz * nz);
        if (len > 0) { nx /= len; ny /= len; nz /= len; }
        cv[i].n[0] = nx; cv[i].n[1] = ny; cv[i].n[2] = nz;
    }
    for (int t = 0; t + 2 < s->ni; t += 3) {
        const ClipV *in[3] = { &cv[s->idx[t]], &cv[s->idx[t + 1]], &cv[s->idx[t + 2]] };
        int inside = 0;
        for (int k = 0; k < 3; k++) inside += in[k]->z >= -in[k]->w;
        if (inside == 3) {
            fill_triangle(rw, in[0], in[1], in[2], color);
            continue;
        }
        if (inside == 0) continue;
        /* clipped by the near plane: a triangle or a quad */
        ClipV poly[4];
        int np = 0;
        for (int k = 0; k < 3; k++) {
            const ClipV *a = in[k], *b = in[(k + 1) % 3];
            bool ain = a->z >= -a->w, bin = b->z >= -b->w;
            if (ain) poly[np++] = *a;
            if (ain != bin) poly[np++] = clip_near(a, b);
        }
        for (int k = 1; k + 1 < np; k++)
            fill_triangle(rw, &poly[0], &poly[k], &poly[k + 1], color);
    }
    free(cv);
}

static void draw_part(void *ud, int kind, int mesh, const RobMat4 *model,
                      const float color[3]) {
    RobWindow *w = ud;
    const Shape *s = kind == ROB_DRAW_MESH ? &w->mesh[mesh]
                   : kind == ROB_DRAW_BOX  ? &w->box : &w->cyl;
    draw_shape(w, s, model, color);
}

/* ── Window ──────────────────────────────────────────────────────────────── */

static LRESULT CALLBACK rob_wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    RobWindow *w = (RobWindow *)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE:
        SetWindowLongPtrW(h, GWLP_USERDATA,
                          (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        break;
    case WM_MOUSEACTIVATE:      /* a click turns R.O.B.; the keys stay the machine's */
        return MA_NOACTIVATE;
    case WM_LBUTTONDOWN:
        if (w) {
            w->dragging = true;
            w->last.x = GET_X_LPARAM(lp);
            w->last.y = GET_Y_LPARAM(lp);
            SetCapture(h);
        }
        return 0;
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
        if (w) w->dragging = false;
        if (msg == WM_LBUTTONUP) ReleaseCapture();
        return 0;
    case WM_MOUSEMOVE:
        if (w && w->dragging) {
            int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            rob_view_camera_drag(&w->cam, x - w->last.x, y - w->last.y);
            w->last.x = x;
            w->last.y = y;
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (w) rob_view_camera_wheel(&w->cam, (float)GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
        return 0;
    case WM_CLOSE:
        if (w) w->close_requested = true;
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (w && w->pix) {
            BITMAPINFO bi = { .bmiHeader = {
                .biSize = sizeof bi.bmiHeader, .biWidth = RW, .biHeight = -RH,
                .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB } };
            SetDIBitsToDevice(dc, 0, 0, RW, RH, 0, 0, 0, RH, w->pix, &bi, DIB_RGB_COLORS);
        }
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* The machine's window: this thread's biggest visible top-level window. */
static BOOL CALLBACK find_main(HWND h, LPARAM lp) {
    HWND *best = (HWND *)lp;
    RECT r, b;
    if (IsWindowVisible(h) && !GetWindow(h, GW_OWNER) && GetWindowRect(h, &r) &&
        (!*best || (GetWindowRect(*best, &b) &&
                    (r.right - r.left) * (r.bottom - r.top) > (b.right - b.left) * (b.bottom - b.top))))
        *best = h;
    return TRUE;
}

/* Beside the machine's window, on the right if it fits, else the left. */
static void place_window(int *x, int *y, int ww, int wh) {
    HWND main = NULL;
    RECT m, work;
    *x = *y = CW_USEDEFAULT;
    EnumThreadWindows(GetCurrentThreadId(), find_main, (LPARAM)&main);
    if (!main || !GetWindowRect(main, &m) ||
        !SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0))
        return;
    *x = m.right + ww <= work.right ? m.right
       : m.left - ww >= work.left ? m.left - ww : work.right - ww;
    *y = m.top + wh <= work.bottom ? m.top : work.bottom - wh;
    if (*y < work.top) *y = work.top;
}

RobWindow *rob_window_create(const char *model_dir, bool famicom_skin) {
    RobWindow *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    w->famicom_skin = famicom_skin;
    w->pix   = malloc((size_t)RW * RH * sizeof *w->pix);
    w->depth = malloc((size_t)RW * RH * sizeof *w->depth);
    w->cyl.v   = malloc(ROB_CYL_VERTS * 6 * sizeof *w->cyl.v);
    w->cyl.idx = malloc(ROB_CYL_IDX * sizeof *w->cyl.idx);
    if (!w->pix || !w->depth || !w->cyl.v || !w->cyl.idx) {
        rob_window_destroy(w);
        return NULL;
    }
    rob_view_cylinder(w->cyl.v, w->cyl.idx);
    w->cyl.nv = ROB_CYL_VERTS;
    w->cyl.ni = ROB_CYL_IDX;
    w->box.v   = (float *)rob_box_verts;
    w->box.idx = (unsigned *)rob_box_idx;
    w->box.nv  = ROB_BOX_VERTS;
    w->box.ni  = ROB_BOX_IDX;
    float l = sqrtf(rob_view_light[0] * rob_view_light[0] + rob_view_light[1] * rob_view_light[1] +
                    rob_view_light[2] * rob_view_light[2]);
    for (int c = 0; c < 3; c++) w->light[c] = rob_view_light[c] / l;
    rob_view_camera_init(&w->cam);
    find_model(w, model_dir);

    HINSTANCE inst = GetModuleHandleW(NULL);
    static bool registered;
    if (!registered) {
        WNDCLASSW wc = {
            .lpfnWndProc = rob_wndproc, .hInstance = inst, .lpszClassName = ROB_CLASS,
            .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
            .hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)),
        };
        registered = RegisterClassW(&wc) != 0;
        if (!registered) {
            fprintf(stderr, "rob: RegisterClass failed (error %lu)\n", (unsigned long)GetLastError());
            rob_window_destroy(w);
            return NULL;
        }
    }
    char title[200];
    wchar_t wtitle[200];
    gemu_window_title(title, sizeof title, "R.O.B. Display", false);
    if (!MultiByteToWideChar(CP_UTF8, 0, title, -1, wtitle, 200)) wtitle[0] = 0;
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, RW, RH };
    AdjustWindowRect(&r, style, FALSE);
    int x, y;
    place_window(&x, &y, r.right - r.left, r.bottom - r.top);
    w->hwnd = CreateWindowExW(0, ROB_CLASS, wtitle, style, x, y,
                              r.right - r.left, r.bottom - r.top, NULL, NULL, inst, w);
    if (!w->hwnd) {
        fprintf(stderr, "rob: CreateWindow failed (error %lu)\n", (unsigned long)GetLastError());
        rob_window_destroy(w);
        return NULL;
    }
    /* beside the machine's window, which keeps the keyboard */
    ShowWindow(w->hwnd, SW_SHOWNOACTIVATE);
    return w;
}

void rob_window_render(RobWindow *w, const RobState *rob) {
    /* the window's own messages: the machine's window pumps the thread's
     * too, but SDL's or GTK's may not reach this one in time */
    MSG m;
    while (PeekMessageW(&m, w->hwnd, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (IsIconic(w->hwnd)) return;
    uint32_t bg = 0;
    for (int c = 0; c < 3; c++)
        bg = bg << 8 | (uint32_t)(rob_view_clear[c] * 255.0f + 0.5f);
    for (int i = 0; i < RW * RH; i++) {
        w->pix[i] = bg;
        w->depth[i] = 1.0f;
    }
    w->pv = rob_view_pv(&w->cam);
    rob_view_draw(rob, w->view, w->n_meshes, draw_part, w);
    InvalidateRect(w->hwnd, NULL, FALSE);
    UpdateWindow(w->hwnd);
}

bool rob_window_close_requested(const RobWindow *w) {
    return w && w->close_requested;
}

void rob_window_destroy(RobWindow *w) {
    if (!w) return;
    if (w->hwnd) {
        SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(w->hwnd);
    }
    for (int i = 0; i < w->n_meshes; i++) {
        free(w->mesh[i].v);
        free(w->mesh[i].idx);
    }
    free(w->cyl.v);
    free(w->cyl.idx);
    free(w->depth);
    free(w->pix);
    free(w);
}
