/* Build-time HLSL-to-DXBC driver over WineHQ libvkd3d-shader.
 *
 * Uses one pfn_open_include resolver for preprocessing, compilation, and
 * dependency recording so Ninja depfiles match the exact files compiled.
 * On Windows, compiles with -municode (wmain) and converts paths between
 * UTF-16 (_wfopen) and UTF-8 so non-ASCII paths round-trip cleanly regardless
 * of the active ANSI code page.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include "vkd3d_shader.h"

struct open_entry {
    const char *buf;
    char *dir;
};

struct include_ctx {
    char *root_dir;
    struct open_entry *open;
    size_t open_count;
    size_t open_cap;
    char **deps;
    size_t deps_count;
    size_t deps_cap;
};

static char *dup_str(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

#ifdef _WIN32
static wchar_t *utf8_to_wide(const char *s) {
    if (!s) return NULL;
    int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (need <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, need) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

static char *wide_to_utf8(const wchar_t *w) {
    if (!w) return NULL;
    int need = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, NULL, 0, NULL, NULL);
    if (need <= 0) return NULL;
    char *s = (char *)malloc((size_t)need);
    if (!s) return NULL;
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, s, need, NULL, NULL) <= 0) {
        free(s);
        return NULL;
    }
    return s;
}

static FILE *open_utf8(const char *path, const wchar_t *wmode) {
    wchar_t *wpath = utf8_to_wide(path);
    if (!wpath) return NULL;
    FILE *f = _wfopen(wpath, wmode);
    free(wpath);
    return f;
}
#else
static FILE *open_utf8(const char *path, const char *mode) {
    return fopen(path, mode);
}
#endif

static char *dirname_of(const char *path) {
    const char *slash = NULL;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') slash = p;
    }
    if (!slash) return dup_str(".");
    if (slash == path) return dup_str("/");
    size_t len = (size_t)(slash - path);
#ifdef _WIN32
    if (len == 2 && path[1] == ':') len = 3;
#endif
    char *out = (char *)malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, path, len);
    out[len] = '\0';
    return out;
}

static bool is_abs_path(const char *path) {
    if (!path || !path[0]) return false;
    if (path[0] == '/' || path[0] == '\\') return true;
#ifdef _WIN32
    if (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'))
        && path[1] == ':') {
        return true;
    }
#endif
    return false;
}

static char *join_path(const char *dir, const char *rel) {
    if (is_abs_path(rel)) return dup_str(rel);
    if (!dir || strcmp(dir, ".") == 0) return dup_str(rel);
    size_t dlen = strlen(dir);
    size_t rlen = strlen(rel);
    bool need_sep = dlen > 0 && dir[dlen - 1] != '/' && dir[dlen - 1] != '\\';
    char *out = (char *)malloc(dlen + (need_sep ? 1 : 0) + rlen + 1);
    if (!out) return NULL;
    memcpy(out, dir, dlen);
    size_t pos = dlen;
    if (need_sep) out[pos++] = '/';
    memcpy(out + pos, rel, rlen + 1);
    return out;
}

static bool add_open(struct include_ctx *ctx, const char *buf, char *dir) {
    if (ctx->open_count == ctx->open_cap) {
        size_t next = ctx->open_cap ? ctx->open_cap * 2 : 16;
        struct open_entry *p = (struct open_entry *)realloc(ctx->open, next * sizeof(*p));
        if (!p) return false;
        ctx->open = p;
        ctx->open_cap = next;
    }
    ctx->open[ctx->open_count].buf = buf;
    ctx->open[ctx->open_count].dir = dir;
    ctx->open_count++;
    return true;
}

static bool record_dep(struct include_ctx *ctx, const char *path) {
    for (size_t i = 0; i < ctx->deps_count; ++i) {
        if (strcmp(ctx->deps[i], path) == 0) return true;
    }
    if (ctx->deps_count == ctx->deps_cap) {
        size_t next = ctx->deps_cap ? ctx->deps_cap * 2 : 16;
        char **p = (char **)realloc(ctx->deps, next * sizeof(*p));
        if (!p) return false;
        ctx->deps = p;
        ctx->deps_cap = next;
    }
    char *copy = dup_str(path);
    if (!copy) return false;
    ctx->deps[ctx->deps_count++] = copy;
    return true;
}

static char *read_file_all(const char *path, size_t *out_size) {
#ifdef _WIN32
    FILE *f = open_utf8(path, L"rb");
#else
    FILE *f = open_utf8(path, "rb");
#endif
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, f) : 0;
    int err = ferror(f);
    fclose(f);
    if (err || got != (size_t)sz) {
        free(buf);
        return NULL;
    }
    buf[got] = '\0';
    *out_size = got;
    return buf;
}

static int open_include_cb(const char *filename, bool local,
        const char *parent_data, void *context, struct vkd3d_shader_code *out) {
    struct include_ctx *ctx = (struct include_ctx *)context;
    const char *parent_dir = ctx->root_dir;
    if (parent_data) {
        for (size_t i = ctx->open_count; i > 0; --i) {
            if (ctx->open[i - 1].buf == parent_data) {
                parent_dir = ctx->open[i - 1].dir;
                break;
            }
        }
    }

    char *candidates[2] = {NULL, NULL};
    size_t cand_count = 0;
    if (local) {
        candidates[cand_count++] = join_path(parent_dir, filename);
        if (strcmp(parent_dir, ctx->root_dir) != 0 && !is_abs_path(filename)) {
            candidates[cand_count++] = join_path(ctx->root_dir, filename);
        }
    } else {
        candidates[cand_count++] = join_path(ctx->root_dir, filename);
    }

    char *chosen = NULL;
    char *buf = NULL;
    size_t sz = 0;
    size_t chosen_idx = 0;
    for (size_t i = 0; i < cand_count; ++i) {
        if (!candidates[i]) continue;
        buf = read_file_all(candidates[i], &sz);
        if (buf) {
            chosen = candidates[i];
            candidates[i] = NULL;
            chosen_idx = i;
            break;
        }
    }

    /* If a higher-priority local candidate missed and we fell back to a later
     * search path, record the missed candidate's parent directory so Ninja
     * rebuilds if a shadowing file is created there later.
     */
    bool shadow_ok = true;
    if (buf && chosen && chosen_idx > 0 && candidates[0]) {
        char *miss_dir = dirname_of(candidates[0]);
        if (!miss_dir || !record_dep(ctx, miss_dir)) shadow_ok = false;
        free(miss_dir);
    }
    for (size_t i = 0; i < cand_count; ++i) free(candidates[i]);

    if (!shadow_ok) {
        free(buf);
        free(chosen);
        return VKD3D_ERROR_OUT_OF_MEMORY;
    }

    if (!buf || !chosen) {
        free(buf);
        free(chosen);
        return VKD3D_ERROR;
    }

    /* Perform all fallible operations BEFORE transferring dir ownership into ctx->open. */
    char *dir = dirname_of(chosen);
    if (!dir || !record_dep(ctx, chosen)) {
        free(dir);
        free(buf);
        free(chosen);
        return VKD3D_ERROR_OUT_OF_MEMORY;
    }
    free(chosen);
    if (!add_open(ctx, buf, dir)) {
        free(dir);
        free(buf);
        return VKD3D_ERROR_OUT_OF_MEMORY;
    }
    out->code = buf;
    out->size = sz;
    return VKD3D_OK;
}

static void close_include_cb(const struct vkd3d_shader_code *code, void *context) {
    struct include_ctx *ctx = (struct include_ctx *)context;
    if (!code || !code->code) return;
    for (size_t i = ctx->open_count; i > 0; --i) {
        if (ctx->open[i - 1].buf == (const char *)code->code) {
            free(ctx->open[i - 1].dir);
            ctx->open[i - 1] = ctx->open[ctx->open_count - 1];
            ctx->open_count--;
            break;
        }
    }
    free((void *)code->code);
}

static void free_ctx(struct include_ctx *ctx) {
    for (size_t i = 0; i < ctx->open_count; ++i) free(ctx->open[i].dir);
    free(ctx->open);
    for (size_t i = 0; i < ctx->deps_count; ++i) free(ctx->deps[i]);
    free(ctx->deps);
    free(ctx->root_dir);
}

static int run_driver(int argc, char **argv) {
    const char *profile = NULL;
    const char *entry = "main";
    const char *output = NULL;
    const char *deps_out = NULL;
    const char *input = NULL;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--version") == 0) {
            printf("impossible-vkd3d-driver %s\n", vkd3d_shader_get_version(NULL, NULL));
            return 0;
        } else if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            profile = argv[++i];
        } else if (strcmp(argv[i], "--entry") == 0 && i + 1 < argc) {
            entry = argv[++i];
        } else if (strcmp(argv[i], "--output") == 0 && i + 1 < argc) {
            output = argv[++i];
        } else if (strcmp(argv[i], "--deps-out") == 0 && i + 1 < argc) {
            deps_out = argv[++i];
        } else if (argv[i][0] != '-' && !input) {
            input = argv[i];
        } else {
            fprintf(stderr, "vkd3d_driver: unknown or incomplete argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (!profile || !output || !input) {
        fprintf(stderr, "usage: vkd3d_driver --profile <prof> [--entry <fn>] [--deps-out <file>] --output <out> <input.hlsl>\n");
        return 2;
    }

    size_t src_size = 0;
    char *src_buf = read_file_all(input, &src_size);
    if (!src_buf) {
        fprintf(stderr, "vkd3d_driver: cannot read %s\n", input);
        return 1;
    }

    struct include_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.root_dir = dirname_of(input);
    char *root_open_dir = ctx.root_dir ? dup_str(ctx.root_dir) : NULL;
    if (!ctx.root_dir || !root_open_dir || !record_dep(&ctx, input) || !add_open(&ctx, src_buf, root_open_dir)) {
        fprintf(stderr, "vkd3d_driver: out of memory\n");
        free(root_open_dir);
        free(src_buf);
        free_ctx(&ctx);
        return 1;
    }

    struct vkd3d_shader_hlsl_source_info hlsl_info;
    memset(&hlsl_info, 0, sizeof(hlsl_info));
    hlsl_info.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
    hlsl_info.entry_point = entry;
    hlsl_info.profile = profile;

    struct vkd3d_shader_preprocess_info preproc_info;
    memset(&preproc_info, 0, sizeof(preproc_info));
    preproc_info.type = VKD3D_SHADER_STRUCTURE_TYPE_PREPROCESS_INFO;
    preproc_info.next = &hlsl_info;
    preproc_info.pfn_open_include = open_include_cb;
    preproc_info.pfn_close_include = close_include_cb;
    preproc_info.include_context = &ctx;

    struct vkd3d_shader_compile_option options[1];
    options[0].name = VKD3D_SHADER_COMPILE_OPTION_STRIP_DEBUG;
    options[0].value = 1;

    struct vkd3d_shader_compile_info info;
    memset(&info, 0, sizeof(info));
    info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    info.next = &preproc_info;
    info.source.code = src_buf;
    info.source.size = src_size;
    info.source_type = VKD3D_SHADER_SOURCE_HLSL;
    info.target_type = VKD3D_SHADER_TARGET_DXBC_TPF;
    info.options = options;
    info.option_count = 1;
    info.log_level = VKD3D_SHADER_LOG_WARNING;
    info.source_name = input;

    struct vkd3d_shader_code out_code;
    memset(&out_code, 0, sizeof(out_code));
    char *messages = NULL;
    int ret = vkd3d_shader_compile(&info, &out_code, &messages);
    if (messages && messages[0]) {
        fprintf(stderr, "%s", messages);
    }
    vkd3d_shader_free_messages(messages);

    if (ret != VKD3D_OK) {
        fprintf(stderr, "vkd3d_driver: compilation failed for %s (%s:%s), ret=%d\n", input, profile, entry, ret);
        vkd3d_shader_free_shader_code(&out_code);
        free(src_buf);
        free_ctx(&ctx);
        return 1;
    }

#ifdef _WIN32
    FILE *of = open_utf8(output, L"wb");
#else
    FILE *of = open_utf8(output, "wb");
#endif
    if (!of || (out_code.size > 0 && fwrite(out_code.code, 1, out_code.size, of) != out_code.size)) {
        fprintf(stderr, "vkd3d_driver: cannot write %s\n", output);
        if (of) fclose(of);
        vkd3d_shader_free_shader_code(&out_code);
        free(src_buf);
        free_ctx(&ctx);
        return 1;
    }
    if (fclose(of) != 0) {
        fprintf(stderr, "vkd3d_driver: error closing %s\n", output);
        vkd3d_shader_free_shader_code(&out_code);
        free(src_buf);
        free_ctx(&ctx);
        return 1;
    }
    vkd3d_shader_free_shader_code(&out_code);

    if (deps_out) {
#ifdef _WIN32
        FILE *df = open_utf8(deps_out, L"wb");
#else
        FILE *df = open_utf8(deps_out, "wb");
#endif
        if (!df) {
            fprintf(stderr, "vkd3d_driver: cannot write deps %s\n", deps_out);
            free(src_buf);
            free_ctx(&ctx);
            return 1;
        }
        for (size_t i = 0; i < ctx.deps_count; ++i) {
            fprintf(df, "%s\n", ctx.deps[i]);
        }
        if (fclose(df) != 0) {
            fprintf(stderr, "vkd3d_driver: error closing deps %s\n", deps_out);
            free(src_buf);
            free_ctx(&ctx);
            return 1;
        }
    }

    free(src_buf);
    free_ctx(&ctx);
    return 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **wargv) {
    char **argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    if (!argv) return 1;
    for (int i = 0; i < argc; ++i) {
        argv[i] = wide_to_utf8(wargv[i]);
        if (!argv[i]) {
            for (int j = 0; j < i; ++j) free(argv[j]);
            free(argv);
            fprintf(stderr, "vkd3d_driver: invalid UTF-16 command-line argument\n");
            return 2;
        }
    }
    int rc = run_driver(argc, argv);
    for (int i = 0; i < argc; ++i) free(argv[i]);
    free(argv);
    return rc;
}
#else
int main(int argc, char **argv) {
    return run_driver(argc, argv);
}
#endif
