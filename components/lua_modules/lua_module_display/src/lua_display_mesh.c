/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_mesh.h"

#include <math.h>
#include <stdint.h>
#include <string.h>
#include "canvas2d_mesh.h"
#include "lua_display_context.h"
#include "lua_display_paint.h"
#include "lua_module_display.h"

#define MAT4_MT "display.Mat4"
#define MESH_MT "display.Mesh"
#define DEPTH_MT "display.DepthBuffer"
#define DEPTH_MAX_DIMENSION 4096
#define DEPTH_CLEAR_BYTE 0xFF
#define DEFAULT_AMBIENT 64

typedef struct {
    canvas2d_mesh_t mesh; /*!< Arrays point into the same userdata block */
    float bounds[6];      /*!< Object-space AABB [min_x, min_y, min_z, max_x, max_y, max_z] */
} lua_display_mesh_t;

typedef struct {
    canvas2d_depth_t depth; /*!< values points just past this header */
} lua_display_depth_t;

static canvas2d_mat4_t *check_mat4(lua_State *L, int index)
{
    return luaL_checkudata(L, index, MAT4_MT);
}

static int mat4_new(lua_State *L)
{
    canvas2d_mat4_t *m = lua_newuserdatauv(L, sizeof(*m), 0);
    canvas2d_mat4_identity(m);
    luaL_setmetatable(L, MAT4_MT);
    return 1;
}

static int mat4_self(lua_State *L, esp_err_t err, const char *operation)
{
    if (err != ESP_OK) {
        return lua_display_error(L, operation, err);
    }
    lua_settop(L, 1);
    return 1;
}

static int mat4_identity(lua_State *L)
{
    canvas2d_mat4_identity(check_mat4(L, 1));
    return mat4_self(L, ESP_OK, "identity");
}

static int mat4_multiply(lua_State *L)
{
    canvas2d_mat4_multiply(check_mat4(L, 1), check_mat4(L, 2), check_mat4(L, 3));
    return mat4_self(L, ESP_OK, "multiply");
}

static void check_floats(lua_State *L, int first, int count, float *out)
{
    static const char *const names[] = {"x", "y", "z", "a", "b", "c", "d", "e", "f"};
    for (int i = 0; i < count; ++i) {
        out[i] = lua_display_check_float(L, first + i, names[i]);
    }
}

static int mat4_translate(lua_State *L)
{
    float v[3];
    check_floats(L, 2, 3, v);
    canvas2d_mat4_translate(check_mat4(L, 1), v[0], v[1], v[2]);
    return mat4_self(L, ESP_OK, "translate");
}

static int mat4_scale(lua_State *L)
{
    float v[3];
    check_floats(L, 2, 2, v);
    v[2] = lua_isnoneornil(L, 4) ? 1.0f : lua_display_check_float(L, 4, "z");
    canvas2d_mat4_scale(check_mat4(L, 1), v[0], v[1], v[2]);
    return mat4_self(L, ESP_OK, "scale");
}

static int mat4_rotate(lua_State *L)
{
    float angle = lua_display_check_float(L, 2, "angle"), v[3];
    check_floats(L, 3, 3, v);
    return mat4_self(L, canvas2d_mat4_rotate(check_mat4(L, 1), angle, v[0], v[1], v[2]), "rotate");
}

static int mat4_perspective(lua_State *L)
{
    float fovy = lua_display_check_float(L, 2, "fovy"), aspect = lua_display_check_float(L, 3, "aspect");
    float near = lua_display_check_float(L, 4, "near"), far = lua_display_check_float(L, 5, "far");
    return mat4_self(L, canvas2d_mat4_perspective(check_mat4(L, 1), fovy, aspect, near, far), "perspective");
}

static int mat4_look_at(lua_State *L)
{
    float v[9];
    check_floats(L, 2, 9, v);
    return mat4_self(L, canvas2d_mat4_look_at(check_mat4(L, 1), v, v + 3, v + 6), "lookAt");
}

static int mat4_transform(lua_State *L)
{
    const float *m = check_mat4(L, 1)->m;
    float v[3];
    check_floats(L, 2, 3, v);
    for (int row = 0; row < 4; ++row) {
        lua_pushnumber(L, m[row] * v[0] + m[4 + row] * v[1] + m[8 + row] * v[2] + m[12 + row]);
    }
    return 4;
}

/* Pushes field and returns its array length, or 0 when the field is nil. */
static size_t field_array(lua_State *L, int table, const char *field)
{
    lua_display_raw_field(L, table, field);
    if (lua_isnil(L, -1)) {
        return 0;
    }
    luaL_checktype(L, -1, LUA_TTABLE);
    return (size_t)lua_rawlen(L, -1);
}

static void fill_floats(lua_State *L, int array, size_t count, float *out, const char *name)
{
    for (size_t i = 0; i < count; ++i) {
        lua_rawgeti(L, array, (lua_Integer)i + 1);
        out[i] = lua_display_check_float(L, -1, name);
        lua_pop(L, 1);
    }
}

static size_t align4(size_t value)
{
    return (value + 3) & ~(size_t)3;
}

static int mesh_new(lua_State *L)
{
    static const char *const fields[] = {"positions", "normals", "uvs", "colors", "indices", NULL};
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_display_check_fields(L, 1, "mesh", fields);
    int base = lua_gettop(L);
    size_t positions = field_array(L, 1, "positions"), normals = field_array(L, 1, "normals");
    size_t uvs = field_array(L, 1, "uvs"), colors = field_array(L, 1, "colors");
    size_t indices = field_array(L, 1, "indices");
    size_t n = positions / 3;
    if (positions == 0 || positions % 3 || n > CANVAS2D_MESH_MAX_VERTICES) {
        return luaL_error(L, "display mesh positions must be 1..%d {x, y, z} triples", CANVAS2D_MESH_MAX_VERTICES);
    }
    if ((normals && normals != n * 3) || (uvs && uvs != n * 2) || (colors && colors != n)) {
        return luaL_error(L, "display mesh normals, uvs and colors must match the vertex count");
    }
    if (lua_isnil(L, base + 5) ? n % 3 : (indices == 0 || indices % 3 || indices > SIZE_MAX / 8)) {
        return luaL_error(L, "display mesh needs whole triangles");
    }
    size_t at_positions = align4(sizeof(lua_display_mesh_t)), at_normals = at_positions + positions * sizeof(float);
    size_t at_uvs = at_normals + normals * sizeof(float), at_colors = at_uvs + uvs * sizeof(float);
    size_t at_indices = at_colors + colors * sizeof(canvas2d_color_t), total = at_indices + indices * sizeof(uint16_t);
    uint8_t *block = lua_newuserdatauv(L, total, 0);
    int self = lua_gettop(L);
    lua_display_mesh_t *mesh = (lua_display_mesh_t *)block;
    memset(mesh, 0, sizeof(*mesh));
    luaL_setmetatable(L, MESH_MT);
    float *p = (float *)(block + at_positions), *nrm = normals ? (float *)(block + at_normals) : NULL;
    float *uv = uvs ? (float *)(block + at_uvs) : NULL;
    canvas2d_color_t *col = colors ? (canvas2d_color_t *)(block + at_colors) : NULL;
    uint16_t *idx = indices ? (uint16_t *)(block + at_indices) : NULL;
    fill_floats(L, base + 1, positions, p, "position");
    fill_floats(L, base + 2, normals, nrm, "normal");
    fill_floats(L, base + 3, uvs, uv, "uv");
    for (size_t i = 0; i < colors; ++i) {
        lua_rawgeti(L, base + 4, (lua_Integer)i + 1);
        col[i] = lua_display_check_color(L, -1, "mesh color");
        lua_pop(L, 1);
    }
    for (size_t i = 0; i < indices; ++i) {
        lua_rawgeti(L, base + 5, (lua_Integer)i + 1);
        int isnum = 0;
        lua_Integer v = lua_tointegerx(L, -1, &isnum);
        if (!isnum || v < 1 || (size_t)v > n) {
            return luaL_error(L, "display mesh index %d must be a vertex number in [1, %d]", (int)i + 1, (int)n);
        }
        idx[i] = (uint16_t)(v - 1);
        lua_pop(L, 1);
    }
    /* Precompute local AABB and pre-normalize normals once so drawMesh can frustum-cull and skip per-vertex sqrtf. */
    float min_x = p[0], min_y = p[1], min_z = p[2];
    float max_x = min_x, max_y = min_y, max_z = min_z;
    for (size_t i = 1; i < n; ++i) {
        float x = p[i * 3], y = p[i * 3 + 1], z = p[i * 3 + 2];
        if (x < min_x) {
            min_x = x;
        } else if (x > max_x) {
            max_x = x;
        }
        if (y < min_y) {
            min_y = y;
        } else if (y > max_y) {
            max_y = y;
        }
        if (z < min_z) {
            min_z = z;
        } else if (z > max_z) {
            max_z = z;
        }
    }
    mesh->bounds[0] = min_x;
    mesh->bounds[1] = min_y;
    mesh->bounds[2] = min_z;
    mesh->bounds[3] = max_x;
    mesh->bounds[4] = max_y;
    mesh->bounds[5] = max_z;

    if (nrm) {
        for (size_t i = 0; i < n; ++i) {
            float *vn = nrm + i * 3;
            float len = sqrtf(vn[0] * vn[0] + vn[1] * vn[1] + vn[2] * vn[2]);
            if (len > 1e-12f && isfinite(len)) {
                float inv = 1.0f / len;
                vn[0] *= inv;
                vn[1] *= inv;
                vn[2] *= inv;
            } else {
                vn[0] = vn[1] = vn[2] = 0.0f;
            }
        }
    }

    bool uv_ok = true;
    if (uv) {
        for (size_t i = 0; i < uvs; ++i) {
            if (!(uv[i] >= -CANVAS2D_MESH_UV_LIMIT && uv[i] <= CANVAS2D_MESH_UV_LIMIT)) {
                uv_ok = false;
                break;
            }
        }
    }

    mesh->mesh = (canvas2d_mesh_t) {
        .positions = p, .normals = nrm, .uvs = uv, .colors = col, .vertex_count = n,
        .indices = idx, .index_count = indices, .bounds = uv_ok ? mesh->bounds : NULL, .prevalidated = uv_ok,
    };
    lua_pushvalue(L, self);
    return 1;
}

static int depth_new(lua_State *L)
{
    int width = lua_display_check_int(L, 1, "width"), height = lua_display_check_int(L, 2, "height");
    if (width < 1 || height < 1 || width > DEPTH_MAX_DIMENSION || height > DEPTH_MAX_DIMENSION) {
        return luaL_error(L, "display depth buffer size must be in [1, %d]", DEPTH_MAX_DIMENSION);
    }
    size_t count = (size_t)width * (size_t)height;
    lua_display_depth_t *depth = lua_newuserdatauv(L, sizeof(*depth) + count * sizeof(uint16_t), 0);
    depth->depth = (canvas2d_depth_t) {
        .values = (uint16_t *)(depth + 1), .width = width, .height = height
    };
    memset(depth->depth.values, DEPTH_CLEAR_BYTE, count * sizeof(uint16_t));
    luaL_setmetatable(L, DEPTH_MT);
    return 1;
}

static int depth_clear(lua_State *L)
{
    lua_display_depth_t *depth = luaL_checkudata(L, 1, DEPTH_MT);
    memset(depth->depth.values, DEPTH_CLEAR_BYTE, (size_t)depth->depth.width * depth->depth.height * sizeof(uint16_t));
    return 0;
}

static void field_vec3(lua_State *L, int table, const char *field, float out[3])
{
    lua_display_raw_field(L, table, field);
    luaL_checktype(L, -1, LUA_TTABLE);
    for (int i = 0; i < 3; ++i) {
        lua_rawgeti(L, -1 - i, i + 1);
    }
    for (int i = 0; i < 3; ++i) {
        out[i] = lua_display_check_float(L, -3 + i, field);
    }
    lua_pop(L, 4);
}

static canvas2d_color_t field_color(lua_State *L, int table, const char *field, canvas2d_color_t fallback)
{
    lua_display_raw_field(L, table, field);
    if (!lua_isnil(L, -1)) {
        fallback = lua_display_check_color(L, -1, field);
    }
    lua_pop(L, 1);
    return fallback;
}

static float field_float(lua_State *L, int table, const char *field)
{
    lua_display_raw_field(L, table, field);
    float value = lua_display_check_float(L, -1, field);
    lua_pop(L, 1);
    return value;
}

int lua_display_draw_mesh(lua_State *L)
{
    static const char *const culls[] = {"back", "none", "front", NULL};
    static const char *const viewport[] = {"x", "y", "width", "height", NULL};
    static const char *const fields[] = {
        "viewProjection", "model", "color", "texture", "depth", "cull", "light", "fog", "viewport", NULL,
    };
    static const char *const light_fields[] = {"direction", "color", "ambient", NULL};
    static const char *const fog_fields[] = {"color", "near", "far", NULL};
    const canvas2d_color_t white = {255, 255, 255, 255}, ambient = {DEFAULT_AMBIENT, DEFAULT_AMBIENT, DEFAULT_AMBIENT, 255};
    const canvas2d_mesh_t *mesh = &((lua_display_mesh_t *)luaL_checkudata(L, 2, MESH_MT))->mesh;
    luaL_checktype(L, 3, LUA_TTABLE);
    lua_display_check_fields(L, 3, "drawMesh", fields);
    canvas2d_mesh_options_t o = {.color = field_color(L, 3, "color", white)};
    canvas2d_mat4_identity(&o.model);
    lua_display_raw_field(L, 3, "model");
    if (!lua_isnil(L, -1)) {
        o.model = *check_mat4(L, -1);
    }
    lua_display_raw_field(L, 3, "viewProjection");
    o.view_projection = *check_mat4(L, -1);
    lua_display_raw_field(L, 3, "depth");
    if (!lua_isnil(L, -1)) {
        o.depth = &((lua_display_depth_t *)luaL_checkudata(L, -1, DEPTH_MT))->depth;
    }
    lua_pop(L, 3);
    o.cull = (canvas2d_cull_t)lua_display_field_option(L, 3, "cull", culls, CANVAS2D_CULL_BACK);
    lua_display_raw_field(L, 3, "light");
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TTABLE);
        int light = lua_gettop(L);
        lua_display_check_fields(L, light, "drawMesh light", light_fields);
        o.lighting = true;
        field_vec3(L, light, "direction", o.light_direction);
        o.light_color = field_color(L, light, "color", white);
        o.ambient = field_color(L, light, "ambient", ambient);
    }
    lua_display_raw_field(L, 3, "fog");
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TTABLE);
        int fog = lua_gettop(L);
        lua_display_check_fields(L, fog, "drawMesh fog", fog_fields);
        o.fog = true;
        o.fog_color = field_color(L, fog, "color", white);
        o.fog_near = field_float(L, fog, "near");
        o.fog_far = field_float(L, fog, "far");
    }
    lua_display_raw_field(L, 3, "viewport");
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TTABLE);
        int box = lua_gettop(L);
        lua_display_check_fields(L, box, "drawMesh viewport", viewport);
        for (int i = 0; i < 4; ++i) {
            o.viewport[i] = field_float(L, box, viewport[i]);
        }
    }
    /* Native handles are borrowed last, once no further Lua work can close them. */
    canvas2d_image_t texture;
    lua_display_raw_field(L, 3, "texture");
    if (!lua_isnil(L, -1)) {
        esp_err_t err = lua_display_borrow_surface(L, -1, &texture);
        if (err != ESP_OK) {
            return luaL_error(L, "%s", err == ESP_ERR_INVALID_STATE ? "display OffscreenCanvas is closed" :
                              "display drawMesh texture must be an OffscreenCanvas");
        }
        if (lua_display_context_owns(L, -1)) {
            return luaL_error(L, "display cannot texture a mesh with the canvas it is drawn onto");
        }
        o.texture = &texture;
    }
    canvas2d_handle_t canvas = lua_display_check_canvas(L);
    size_t triangles = 0;
    esp_err_t err = canvas2d_draw_mesh(canvas, mesh, &o, &triangles);
    if (err != ESP_OK) {
        return lua_display_error(L, "drawMesh", err);
    }
    lua_pushinteger(L, (lua_Integer)triangles);
    return 1;
}

static void new_type(lua_State *L, const char *name, const luaL_Reg *methods)
{
    if (luaL_newmetatable(L, name)) {
        lua_newtable(L);
        luaL_setfuncs(L, methods, 0);
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
}

void lua_display_mesh_open(lua_State *L)
{
    static const luaL_Reg mat4_methods[] = {
        {"identity", mat4_identity}, {"multiply", mat4_multiply}, {"translate", mat4_translate},
        {"rotate", mat4_rotate}, {"scale", mat4_scale}, {"perspective", mat4_perspective},
        {"lookAt", mat4_look_at}, {"transform", mat4_transform},
        {NULL, NULL},
    };
    static const luaL_Reg mesh_methods[] = {{NULL, NULL}};
    static const luaL_Reg depth_methods[] = {{"clear", depth_clear}, {NULL, NULL}};
    static const luaL_Reg functions[] = {
        {"Mat4", mat4_new}, {"Mesh", mesh_new}, {"DepthBuffer", depth_new},
        {NULL, NULL},
    };
    new_type(L, MAT4_MT, mat4_methods);
    new_type(L, MESH_MT, mesh_methods);
    new_type(L, DEPTH_MT, depth_methods);
    luaL_setfuncs(L, functions, 0);
}
