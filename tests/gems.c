/* Exercise startup gems, demand-loaded C + C-compiled .rb hybrid gems,
 * autoload integration, idempotent require, and frozen $LOADED_FEATURES. */
#include "rb_internal.h"
#include <stdio.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#define OK(expr) CHECK((expr) == RB_OK)

extern const unsigned char rb_gem_demo_image[];
extern const size_t rb_gem_demo_image_size;

static int demo_init_calls;

static rb_status demo_native_mul(rb_handle_scope *sc, rb_handle self, uint32_t argc,
                                 const rb_handle *args, rb_handle *out, void *ctx) {
    int64_t a, b;
    (void)self; (void)ctx;
    if (argc != 2) {
        rb_handle err;
        rb_status st = rb_get_constant(sc, NULL, "ArgumentError", &err);
        return st == RB_OK ? rb_raise(sc, err, "wrong number of arguments") : st;
    }
    if (rb_get_integer(sc, args[0], &a) != RB_OK) return RB_EXCEPTION;
    if (rb_get_integer(sc, args[1], &b) != RB_OK) return RB_EXCEPTION;
    return rb_make_integer(sc, a * b, out);
}

static rb_status demo_c_init(rb_handle_scope *sc) {
    rb_handle mod;
    rb_status st;
    ++demo_init_calls;
    st = rb_define_module(sc, NULL, "DemoGem", &mod);
    if (st != RB_OK) return st;
    return rb_define_module_function(sc, mod, "native_mul", demo_native_mul, NULL);
}

static void expect_int(rb_handle_scope *sc, const char *src, int64_t expected) {
    rb_handle h;
    int64_t n = 0;
    OK(rb_eval(sc, src, strlen(src), NULL, &h));
    OK(rb_get_integer(sc, h, &n));
    CHECK(n == expected);
}

static const rb_gem_desc require_table[] = {
    {"demo", demo_c_init, rb_gem_demo_image, &rb_gem_demo_image_size, RB_GEM_REQUIRE},
    {NULL, NULL, NULL, NULL, 0}
};

static const rb_gem_desc startup_table[] = {
    {"demo", demo_c_init, rb_gem_demo_image, &rb_gem_demo_image_size, RB_GEM_STARTUP},
    {NULL, NULL, NULL, NULL, 0}
};

int main(void) {
    rb_state *s;
    rb_handle_scope sc;

    /* 1. Default shipping Math startup gem (no $LOADED_FEATURES pollution). */
    OK(rb_open(NULL, &s));
    OK(rb_scope_open(s, &sc));
    expect_int(&sc, "$LOADED_FEATURES.length", 0);
    expect_int(&sc, "Math.sqrt(144).to_i + Math::PI.to_i * 10", 42);
    OK(rb_scope_close(&sc));
    rb_close(s);

    /* 2. Demand-loaded C + .rb hybrid gem via require. */
    demo_init_calls = 0;
    OK(rb_open(NULL, &s));
    s->gem_table = require_table;
    OK(rb_scope_open(s, &sc));
    expect_int(&sc, "begin; DemoGem; 0; rescue NameError; 1; end", 1);
    expect_int(&sc, "begin; require './demo'; 0; rescue LoadError; 1; end", 1);
    CHECK(demo_init_calls == 0);
    expect_int(&sc, "require('demo') ? 1 : 0", 1);
    CHECK(demo_init_calls == 1);
    expect_int(&sc, "DemoGem.native_mul(6, 7)", 42);
    expect_int(&sc, "DemoGem.combine(12)", 42);
    expect_int(&sc, "DemoAuto", 42);
    expect_int(&sc, "$LOADED_FEATURES.length", 1);
    expect_int(&sc, "$LOADED_FEATURES[0] == 'demo' && $LOADED_FEATURES[0].frozen? ? 1 : 0", 1);
    expect_int(&sc, "require('demo') ? 1 : 0", 0);
    CHECK(demo_init_calls == 1);
    expect_int(&sc, "$LOADED_FEATURES.length", 1);
    OK(rb_scope_close(&sc));
    rb_close(s);

    /* 3. autoload integration for demand-loaded hybrid gem. */
    demo_init_calls = 0;
    OK(rb_open(NULL, &s));
    s->gem_table = require_table;
    OK(rb_scope_open(s, &sc));
    expect_int(&sc, "autoload :DemoAuto, 'demo'; DemoAuto", 42);
    CHECK(demo_init_calls == 1);
    expect_int(&sc, "require('demo') ? 1 : 0", 0);
    expect_int(&sc, "$LOADED_FEATURES.length", 1);
    OK(rb_scope_close(&sc));
    rb_close(s);

    /* 4. Frozen $LOADED_FEATURES rejects require before running C init. */
    demo_init_calls = 0;
    OK(rb_open(NULL, &s));
    s->gem_table = require_table;
    OK(rb_scope_open(s, &sc));
    rb_header_of(s->core[RB_CORE_FEATURES])->flags |= RB_OBJ_FROZEN;
    expect_int(&sc, "begin; require 'demo'; 0; rescue FrozenError; 1; end", 1);
    CHECK(demo_init_calls == 0);
    OK(rb_scope_close(&sc));
    rb_close(s);

    /* 5. Startup C + .rb hybrid gem installed via rb_gems_install. */
    demo_init_calls = 0;
    OK(rb_open(NULL, &s));
    s->gem_table = startup_table;
    OK(rb_gems_install(s));
    OK(rb_scope_open(s, &sc));
    CHECK(demo_init_calls == 1);
    expect_int(&sc, "DemoGem.combine(12)", 42);
    expect_int(&sc, "$LOADED_FEATURES.length", 0);
    OK(rb_scope_close(&sc));
    rb_close(s);

    return 0;
}
