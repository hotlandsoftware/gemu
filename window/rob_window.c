/* rob_window.c - the R.O.B. window: OpenGL 3.3 in an SDL window, the model
 * through assimp.  The scene is rob_view.c's. */
#include "rob_window.h"
#include "rob_view.h"
#include <SDL2/SDL.h>
#include "gemu/gemu_display.h"
#include <epoxy/gl.h>
#include <assimp/cimport.h>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <assimp/material.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROB_WIN_W ROB_VIEW_W
#define ROB_WIN_H ROB_VIEW_H
#define ROB_MAX_MESHES 16

/* ── GL mesh ─────────────────────────────────────────────────────────────── */
typedef struct {
    GLuint vao, vbo, ebo;
    int    n_idx;
} RobMesh;

/* ── Window ──────────────────────────────────────────────────────────────── */
struct RobWindow {
    SDL_Window   *win;
    SDL_GLContext ctx;
    Uint32        win_id;
    GLuint        prog;
    GLint         u_mvp, u_model, u_color, u_light;
    RobMesh       meshes[ROB_MAX_MESHES];
    RobViewMesh   view[ROB_MAX_MESHES];
    int           n_meshes;
    GLuint        bound;      /* the VAO bound while drawing */
    RobMat4       pv;
    /* Shared gyro cylinder mesh */
    GLuint        gyro_vao, gyro_vbo, gyro_ebo;
    GLuint        box_vao, box_vbo, box_ebo;
    RobCamera     cam;        /* orbits ROB's centre */
    bool          dragging;
    bool          famicom_skin;
    bool          close_requested;
};

/* One shape of the scene (rob_view_draw's callback). */
static void draw_part(void *ud, int kind, int mesh, const RobMat4 *model,
                      const float color[3]) {
    RobWindow *w = ud;
    GLuint vao = kind == ROB_DRAW_MESH ? w->meshes[mesh].vao
               : kind == ROB_DRAW_BOX  ? w->box_vao : w->gyro_vao;
    int n = kind == ROB_DRAW_MESH ? w->meshes[mesh].n_idx
          : kind == ROB_DRAW_BOX  ? ROB_BOX_IDX : ROB_CYL_IDX;
    RobMat4 mvp = rob_mat4_mul(w->pv, *model);
    glUniformMatrix4fv(w->u_mvp,   1, GL_FALSE, mvp.m);
    glUniformMatrix4fv(w->u_model, 1, GL_FALSE, model->m);
    glUniform3fv(w->u_color, 1, color);
    if (vao != w->bound) glBindVertexArray(w->bound = vao);
    glDrawElements(GL_TRIANGLES, n, GL_UNSIGNED_INT, 0);
}

/* ── Shaders ─────────────────────────────────────────────────────────────── */
static const char *VS_SRC =
    "#version 330 core\n"
    "layout(location=0) in vec3 aPos;\n"
    "layout(location=1) in vec3 aNorm;\n"
    "uniform mat4 uMVP;\n"
    "uniform mat4 uModel;\n"
    "out vec3 vNorm;\n"
    "void main() {\n"
    "    gl_Position = uMVP * vec4(aPos, 1.0);\n"
    "    vNorm = normalize(mat3(uModel) * aNorm);\n"
    "}\n";

static const char *FS_SRC =
    "#version 330 core\n"
    "in vec3 vNorm;\n"
    "out vec4 FragColor;\n"
    "uniform vec3 uColor;\n"
    "uniform vec3 uLight;\n"
    "void main() {\n"
    "    float d = max(dot(normalize(vNorm), normalize(uLight)), 0.0);\n"
    "    vec3 c = uColor * (0.25 + 0.75 * d);\n"
    "    FragColor = vec4(c, 1.0);\n"
    "}\n";

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char buf[512]; glGetShaderInfoLog(s, 512, NULL, buf);
        fprintf(stderr, "rob: shader error: %s\n", buf);
    }
    return s;
}

static GLuint build_program(void) {
    GLuint vs = compile_shader(GL_VERTEX_SHADER,   VS_SRC);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, FS_SRC);
    GLuint p  = glCreateProgram();
    glAttachShader(p, vs); glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs); glDeleteShader(fs);
    return p;
}

/* ── Model loading ───────────────────────────────────────────────────────── */
static void get_material_color(const struct aiScene *sc, unsigned mat_idx,
                                float *out_r, float *out_g, float *out_b) {
    *out_r = *out_g = *out_b = 0.85f;
    if (mat_idx >= sc->mNumMaterials) return;
    struct aiMaterial *mat = sc->mMaterials[mat_idx];
    struct aiColor4D col;
    /* Try PBR base color first (glTF), then fall back to diffuse */
    if (AI_SUCCESS == aiGetMaterialColor(mat, AI_MATKEY_BASE_COLOR, &col) ||
        AI_SUCCESS == aiGetMaterialColor(mat, AI_MATKEY_COLOR_DIFFUSE, &col)) {
        *out_r = col.r; *out_g = col.g; *out_b = col.b;
    }
}

static void load_node(RobWindow *w, const struct aiScene *sc,
                      const struct aiNode *node) {
    if (w->n_meshes >= ROB_MAX_MESHES) return;

    const char *name = node->mName.data;

    for (unsigned mi = 0; mi < node->mNumMeshes && w->n_meshes < ROB_MAX_MESHES; mi++) {
        struct aiMesh *am = sc->mMeshes[node->mMeshes[mi]];

        /* Build interleaved [x y z nx ny nz] buffer */
        float *vbuf = malloc(am->mNumVertices * 6 * sizeof(float));
        for (unsigned vi = 0; vi < am->mNumVertices; vi++) {
            vbuf[vi*6+0] = am->mVertices[vi].x;
            vbuf[vi*6+1] = am->mVertices[vi].y;
            vbuf[vi*6+2] = am->mVertices[vi].z;
            if (am->mNormals) {
                vbuf[vi*6+3] = am->mNormals[vi].x;
                vbuf[vi*6+4] = am->mNormals[vi].y;
                vbuf[vi*6+5] = am->mNormals[vi].z;
            } else {
                vbuf[vi*6+3] = 0; vbuf[vi*6+4] = 1; vbuf[vi*6+5] = 0;
            }
        }
        unsigned n_idx = am->mNumFaces * 3;
        unsigned *ibuf = malloc(n_idx * sizeof(unsigned));
        for (unsigned fi = 0; fi < am->mNumFaces; fi++) {
            ibuf[fi*3+0] = am->mFaces[fi].mIndices[0];
            ibuf[fi*3+1] = am->mFaces[fi].mIndices[1];
            ibuf[fi*3+2] = am->mFaces[fi].mIndices[2];
        }

        RobMesh *rm = &w->meshes[w->n_meshes++];
        glGenVertexArrays(1, &rm->vao);
        glGenBuffers(1, &rm->vbo);
        glGenBuffers(1, &rm->ebo);
        glBindVertexArray(rm->vao);
        glBindBuffer(GL_ARRAY_BUFFER, rm->vbo);
        glBufferData(GL_ARRAY_BUFFER, am->mNumVertices * 6 * sizeof(float), vbuf, GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, rm->ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, n_idx * sizeof(unsigned), ibuf, GL_STATIC_DRAW);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)0);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)(3*sizeof(float)));
        glEnableVertexAttribArray(1);
        glBindVertexArray(0);
        free(vbuf); free(ibuf);

        rm->n_idx = (int)n_idx;
        RobViewMesh *vm = &w->view[w->n_meshes - 1];
        get_material_color(sc, am->mMaterialIndex,
                           &vm->color[0], &vm->color[1], &vm->color[2]);
        /* Translation from node transform (aiMatrix4x4 is row-major) */
        rob_view_mesh_setup(vm, name, w->famicom_skin, node->mTransformation.a4,
                            node->mTransformation.b4, node->mTransformation.c4);
    }

    for (unsigned ci = 0; ci < node->mNumChildren; ci++)
        load_node(w, sc, node->mChildren[ci]);
}

/* ── Public API ──────────────────────────────────────────────────────────── */
static int SDLCALL rob_event_watch(void *ud, SDL_Event *e);

RobWindow *rob_window_create(const char *model_dir, bool famicom_skin) {
    char path[512];
    snprintf(path, sizeof path, "%s/ROB.gltf", model_dir);

    /* SDL OpenGL attributes must be set before creating the window */
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);

    RobWindow *w = calloc(1, sizeof *w);
    w->famicom_skin = famicom_skin;
    char title[200];
    gemu_window_title(title, sizeof(title), "R.O.B. Display", false);
    w->win = SDL_CreateWindow(title, SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                              ROB_WIN_W, ROB_WIN_H, SDL_WINDOW_OPENGL | SDL_WINDOW_SHOWN);
    if (!w->win) {
        fprintf(stderr, "rob: SDL_CreateWindow: %s\n", SDL_GetError());
        free(w); return NULL;
    }
    w->win_id = SDL_GetWindowID(w->win);

    w->ctx = SDL_GL_CreateContext(w->win);
    if (!w->ctx) {
        fprintf(stderr, "rob: SDL_GL_CreateContext: %s\n", SDL_GetError());
        SDL_DestroyWindow(w->win); free(w); return NULL;
    }
    SDL_GL_MakeCurrent(w->win, w->ctx);

    /* Disable VSync: the NES emulator uses audio-based frame sync as the
     * master clock. VSync on this secondary window would add a second
     * synchronisation point and cause intermittent audio buffer starvation. */
    SDL_GL_SetSwapInterval(0);

    glEnable(GL_DEPTH_TEST);
    glClearColor(rob_view_clear[0], rob_view_clear[1], rob_view_clear[2], 1.0f);

    w->prog  = build_program();
    w->u_mvp   = glGetUniformLocation(w->prog, "uMVP");
    w->u_model = glGetUniformLocation(w->prog, "uModel");
    w->u_color = glGetUniformLocation(w->prog, "uColor");
    w->u_light = glGetUniformLocation(w->prog, "uLight");

    const struct aiScene *sc = aiImportFile(path,
        aiProcess_Triangulate | aiProcess_GenSmoothNormals);
    if (!sc) {
        fprintf(stderr, "rob: assimp: %s\n", aiGetErrorString());
    } else {
        load_node(w, sc, sc->mRootNode);
        aiReleaseImport(sc);
    }

    /* Gyro cylinder mesh (reused for all gyro parts, different model matrices) */
    float gyro_verts[ROB_CYL_VERTS * 6];
    unsigned gyro_idx[ROB_CYL_IDX];
    rob_view_cylinder(gyro_verts, gyro_idx);

    glGenVertexArrays(1, &w->gyro_vao);
    glGenBuffers(1, &w->gyro_vbo);
    glGenBuffers(1, &w->gyro_ebo);
    glBindVertexArray(w->gyro_vao);
    glBindBuffer(GL_ARRAY_BUFFER, w->gyro_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof gyro_verts, gyro_verts, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, w->gyro_ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof gyro_idx, gyro_idx, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)(3*sizeof(float)));
    glEnableVertexAttribArray(1);
    glBindVertexArray(0);

    glGenVertexArrays(1, &w->box_vao);
    glGenBuffers(1, &w->box_vbo);
    glGenBuffers(1, &w->box_ebo);
    glBindVertexArray(w->box_vao);
    glBindBuffer(GL_ARRAY_BUFFER, w->box_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof rob_box_verts, rob_box_verts, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, w->box_ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof rob_box_idx, rob_box_idx, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)(3*sizeof(float)));
    glEnableVertexAttribArray(1);
    glBindVertexArray(0);

    rob_view_camera_init(&w->cam);

    SDL_AddEventWatch(rob_event_watch, w);

    SDL_GL_MakeCurrent(NULL, NULL);
    return w;
}

void rob_window_render(RobWindow *w, const RobState *rob) {
    SDL_GL_MakeCurrent(w->win, w->ctx);

    glViewport(0, 0, ROB_WIN_W, ROB_WIN_H);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    w->pv = rob_view_pv(&w->cam);
    glUseProgram(w->prog);
    glUniform3fv(w->u_light, 1, rob_view_light);
    w->bound = 0;
    rob_view_draw(rob, w->view, w->n_meshes, draw_part, w);
    glBindVertexArray(0);

    SDL_GL_SwapWindow(w->win);
    SDL_GL_MakeCurrent(NULL, NULL);
}

/* SDL event watch - fires for every event as it enters the queue, even when
 * gemu_display_poll() is draining the queue on the same SDL_PollEvent call. */
static int SDLCALL rob_event_watch(void *ud, SDL_Event *e) {
    RobWindow *w = ud;
    switch (e->type) {
    case SDL_MOUSEBUTTONDOWN:
        if (e->button.windowID == w->win_id && e->button.button == SDL_BUTTON_LEFT)
            w->dragging = true;
        break;
    case SDL_MOUSEBUTTONUP:
        if (e->button.button == SDL_BUTTON_LEFT)
            w->dragging = false;
        break;
    case SDL_MOUSEMOTION:
        if (w->dragging)
            rob_view_camera_drag(&w->cam, e->motion.xrel, e->motion.yrel);
        break;
    case SDL_MOUSEWHEEL:
        if (e->wheel.windowID == w->win_id)
            rob_view_camera_wheel(&w->cam, (float)e->wheel.y);
        break;
    case SDL_WINDOWEVENT:
        if (e->window.windowID == w->win_id &&
            e->window.event == SDL_WINDOWEVENT_CLOSE)
            w->close_requested = true;
        break;
    default: break;
    }
    return 1; /* always pass event through */
}

bool rob_window_close_requested(const RobWindow *w) {
    return w && w->close_requested;
}

void rob_window_destroy(RobWindow *w) {
    if (!w) return;
    SDL_DelEventWatch(rob_event_watch, w);
    SDL_GL_MakeCurrent(w->win, w->ctx);
    glDeleteVertexArrays(1, &w->gyro_vao);
    glDeleteBuffers(1, &w->gyro_vbo);
    glDeleteBuffers(1, &w->gyro_ebo);
    glDeleteVertexArrays(1, &w->box_vao);
    glDeleteBuffers(1, &w->box_vbo);
    glDeleteBuffers(1, &w->box_ebo);
    SDL_GL_DeleteContext(w->ctx);
    SDL_DestroyWindow(w->win);
    free(w);
}
