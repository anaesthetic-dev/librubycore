#include "../src/rb_internal.h"
#include "../tools/test_align.h"
#include <stdio.h>

#define FRONT_CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); \
} } while (0)

typedef union front_allocation {
    rb_test_alignment alignment;
    struct { size_t size; } info;
} front_allocation;
typedef struct front_tracker { size_t bytes, calls, deny_at; } front_tracker;

static void *front_allocate(void *context, void *old, size_t before, size_t after) {
    front_tracker *t = context;
    front_allocation *a = old ? (front_allocation *)old - 1 : NULL, *b;
    FRONT_CHECK(a ? a->info.size == before : before == 0);
    if (!after) {
        if (a) { t->bytes -= before; memset(old, 0xa5, before); free(a); }
        return NULL;
    }
    ++t->calls;
    if (t->deny_at && t->calls >= t->deny_at) return NULL;
    FRONT_CHECK(after <= SIZE_MAX - sizeof(*b));
    b = malloc(sizeof(*b) + after); FRONT_CHECK(b);
    b->info.size = after;
    if (old) memcpy(b + 1, old, before < after ? before : after);
    if (a) { memset(old, 0xa5, before); free(a); }
    t->bytes = t->bytes - before + after;
    return b + 1;
}
static rb_state *front_open(front_tracker *t, rb_handle_scope *scope) {
    rb_config config = {front_allocate, t, 16u * 1024u * 1024u};
    rb_state *s;
    FRONT_CHECK(rb_open(&config, &s) == RB_OK);
    s->flags |= RB_STRESS;
    FRONT_CHECK(rb_scope_open(s, scope) == RB_OK);
    return s;
}
static void front_close(front_tracker *t, rb_handle_scope *scope) {
    rb_state *s = scope->state;
    FRONT_CHECK(s->gc.allocated_bytes == t->bytes);
    FRONT_CHECK(rb_scope_close(scope) == RB_OK);
    rb_close(s); FRONT_CHECK(t->bytes == 0);
}
static void front_report(rb_handle_scope *scope, const char *source, rb_status status) {
    rb_handle error;
    char text[256]; size_t length;
    fprintf(stderr, "frontend status %u for: %s\n", (unsigned)status, source);
    if (rb_error(scope, &error) == RB_OK &&
        rb_copy_string(scope, error, text, sizeof(text), &length) == RB_OK)
        fprintf(stderr, "%.*s\n", (int)length, text);
}
static rb_handle front_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle result;
    rb_status status = rb_eval(scope, source, strlen(source), binding, &result);
    if (status != RB_OK) front_report(scope, source, status);
    FRONT_CHECK(status == RB_OK);
    return result;
}
static rb_value front_value(rb_handle_scope *scope, rb_handle handle) {
    rb_value value;
    FRONT_CHECK(rb_handle_get(scope, handle, &value) == RB_OK);
    return value;
}
static int64_t front_integer(rb_handle_scope *scope, rb_handle handle) {
    int64_t value;
    FRONT_CHECK(rb_get_integer(scope, handle, &value) == RB_OK);
    return value;
}
static int front_symbol(rb_state *s, rb_value value, const char *text) {
    uint32_t index;
    rb_name *name;
    if (!rb_is_symbol(value)) return 0;
    index = rb_symbol_index(value);
    FRONT_CHECK(index < s->symbol_count && s->symbols[index].name);
    FRONT_CHECK(s->symbols[index].generation == rb_symbol_generation(value));
    name = (rb_name *)s->symbols[index].name;
    return name->length == strlen(text) && !memcmp(name->bytes, text, name->length);
}
static void front_error(rb_handle_scope *scope, const char *source,
                        const rb_handle *binding, unsigned klass) {
    rb_handle result;
    rb_value value;
    rb_status status = rb_eval(scope, source, strlen(source), binding, &result);
    if (status != RB_EXCEPTION) front_report(scope, source, status);
    FRONT_CHECK(status == RB_EXCEPTION);
    value = front_value(scope, result);
    FRONT_CHECK(rb_type(value, RB_T_EXCEPTION));
    FRONT_CHECK(rb_header_of(value)->klass == (rb_class *)rb_header_of(scope->state->core[klass]));
    FRONT_CHECK(scope->state->current->frame_count == 0 && scope->state->current->cont_count == 0);
}
static rb_code *front_compile(rb_handle_scope *scope, const char *source) {
    rb_code *code = NULL;
    rb_handle handle;
    rb_value text = rb_string_new(scope->state, source, strlen(source));
    rb_status status;
    FRONT_CHECK(text != RB_UNDEF);
    status = rb_compile_text(scope->state, text, NULL, &code);
    if (status != RB_OK) front_report(scope, source, status);
    FRONT_CHECK(status == RB_OK && code);
    FRONT_CHECK(rb_handle_push(scope, rb_heap_value(code), &handle) == RB_OK);
    return code;
}

static rb_class_site front_class_site(rb_state *s, rb_code *code, const char *name,
                                      uint32_t *position) {
    uint32_t pc;
    rb_class_site site = {0};
    for (pc = 0; pc < code->word_count; pc += 4) {
        FRONT_CHECK(rb_code_word(code,pc) != OP_CLASS);
        if (rb_code_word(code,pc) != OP_CLASS_EXT) continue;
        FRONT_CHECK(rb_code_word(code,pc+1) < code->register_count && rb_code_word(code,pc+3) == 0);
        FRONT_CHECK(code->metadata_bytes >= sizeof(site));
        FRONT_CHECK(rb_code_word(code,pc+2) <= code->metadata_bytes - sizeof(site));
        memcpy(&site, code->metadata + rb_code_word(code,pc+2), sizeof(site));
        FRONT_CHECK(site.flags & RB_META_CLASS);
        FRONT_CHECK(site.name < code->constant_count && site.body < code->constant_count);
        FRONT_CHECK(rb_type(code->constants[site.body], RB_T_CODE));
        if (front_symbol(s, code->constants[site.name], name)) {
            if (position) *position = pc;
            return site;
        }
    }
    FRONT_CHECK(0);
    return site;
}
static unsigned front_sends(rb_state *s, rb_code *code, const char *name, unsigned argc,
                             uint32_t *position) {
    uint32_t pc;
    unsigned count = 0;
    for (pc = 0; pc < code->word_count; pc += 4) if (rb_code_word(code,pc) == OP_SEND) {
        rb_site site;
        FRONT_CHECK(code->metadata_bytes >= sizeof(site));
        FRONT_CHECK(rb_code_word(code,pc+3) <= code->metadata_bytes - sizeof(site));
        memcpy(&site, code->metadata + rb_code_word(code,pc+3), sizeof(site));
        FRONT_CHECK(!(site.flags & RB_META_CLASS));
        FRONT_CHECK(site.selector < code->constant_count);
        FRONT_CHECK(site.args >= code->local_count && site.args < code->register_count);
        FRONT_CHECK(site.argc <= code->register_count - site.args);
        if (front_symbol(s, code->constants[site.selector], name)) {
            FRONT_CHECK(site.argc == argc && (site.flags & 1u));
            ++count; if (position) *position = pc;
        }
    }
    return count;
}
static void front_metadata(void) {
    front_tracker t = {0}; rb_handle_scope scope; rb_state *s = front_open(&t, &scope);
    rb_code *code, *base, *child;
    rb_class_site site;
    uint32_t class_pc, call_pc;
    code = front_compile(&scope,
        "outer=7; class FrontMetaBase; (9); end; "
        "class FrontMetaChild < front_parent(:base); "
        "outer; outer=1; outer; protected(:secret); "
        "def secret(); :front_nested; end; end; "
        "after=8; front_tail(:tail, after)");
    rb_collect(s); rb_collect(s);
    FRONT_CHECK(code->local_count == 2);
    site = front_class_site(s, code, "FrontMetaBase", NULL);
    FRONT_CHECK(site.flags == RB_META_CLASS && site.superclass == 0);
    base = (rb_code *)rb_header_of(code->constants[site.body]);
    FRONT_CHECK(rb_code_flags(base) == C_CLASS && base->local_count == 0);
    site = front_class_site(s, code, "FrontMetaChild", &class_pc);
    FRONT_CHECK(site.flags == (RB_META_CLASS | 1u));
    FRONT_CHECK(front_sends(s, code, "front_parent", 1, &call_pc) == 1);
    FRONT_CHECK(call_pc < class_pc && rb_code_word(code,call_pc+1) == site.superclass);
    FRONT_CHECK(site.superclass >= code->local_count && site.superclass < code->register_count);
    FRONT_CHECK(front_sends(s, code, "front_tail", 2, NULL) == 1);
    child = (rb_code *)rb_header_of(code->constants[site.body]);
    FRONT_CHECK(rb_code_flags(child) == C_CLASS && child->local_count == 1);
    FRONT_CHECK(front_symbol(s, child->local_names[0], "outer"));
    FRONT_CHECK(front_sends(s, child, "outer", 0, NULL) == 1);
    FRONT_CHECK(front_sends(s, child, "protected", 1, NULL) == 1);
    front_close(&t, &scope);
}

static void front_compile_gc(void) {
    front_tracker t = {0}; rb_handle_scope scope; rb_state *s = front_open(&t, &scope);
    char source[16384]; size_t used;
    unsigned i;
    uint64_t collections;
    int n;
    rb_code *code, *body, *nested;
    rb_class_site site;
    n = snprintf(source, sizeof(source),
        "outer=:front_gc_outer; class FrontCompileGC < parent(:front_gc_super); "
        "class FrontNestedGC; def value(); :front_gc_nested; end; end; "
        "body_local=:front_gc_local; def payload(); ");
    FRONT_CHECK(n > 0 && (size_t)n < sizeof(source)); used = (size_t)n;
    for (i = 0; i < 1024; ++i) {
        n = snprintf(source + used, sizeof(source) - used, ":front_gc_%u;", i);
        FRONT_CHECK(n > 0 && (size_t)n < sizeof(source) - used); used += (size_t)n;
    }
    n = snprintf(source + used, sizeof(source) - used, "end; end; tail=:front_gc_tail");
    FRONT_CHECK(n > 0 && (size_t)n < sizeof(source) - used);
    rb_collect(s); collections = s->collections;
    code = front_compile(&scope, source);
    /* Complete a cycle inside the nested body while its enclosing names are live. */
    FRONT_CHECK(s->collections > collections);
    rb_collect(s); rb_collect(s);
    site = front_class_site(s, code, "FrontCompileGC", NULL);
    body = (rb_code *)rb_header_of(code->constants[site.body]);
    FRONT_CHECK(body->local_count == 1 && front_symbol(s, body->local_names[0], "body_local"));
    site = front_class_site(s, body, "FrontNestedGC", NULL);
    FRONT_CHECK(site.flags == RB_META_CLASS && site.superclass == 0);
    nested = (rb_code *)rb_header_of(body->constants[site.body]);
    FRONT_CHECK(rb_code_flags(nested) == C_CLASS && nested->local_count == 0);
    FRONT_CHECK(front_sends(s, code, "parent", 1, NULL) == 1);
    front_close(&t, &scope);
}

static rb_status front_last(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                             const rb_handle *arguments, rb_handle *out, void *context) {
    unsigned *seen = context;
    (void)scope; (void)receiver;
    FRONT_CHECK(argc);
    *seen = argc; *out = arguments[argc-1];
    return RB_OK;
}
static void front_call_source(char *source, size_t capacity, unsigned argc) {
    size_t used = 0;
    unsigned i;
    int n = snprintf(source, capacity, "front_last(");
    FRONT_CHECK(n > 0 && (size_t)n < capacity); used = (size_t)n;
    for (i = 0; i < argc; ++i) {
        n = snprintf(source + used, capacity - used, "%s:a%u", i ? "," : "", i);
        FRONT_CHECK(n > 0 && (size_t)n < capacity - used); used += (size_t)n;
    }
    FRONT_CHECK(used + 2 <= capacity); source[used++] = ')'; source[used] = 0;
}
static void front_symbols(void) {
    front_tracker t = {0}; rb_handle_scope scope; rb_state *s = front_open(&t, &scope);
    rb_handle result, held;
    rb_value value;
    rb_array *array;
    char source[2048]; unsigned seen = 0;
    held = front_eval(&scope, ":front_live_symbol", NULL);
    rb_collect(s); rb_collect(s);
    FRONT_CHECK(front_symbol(s, front_value(&scope, held), "front_live_symbol"));
    result = front_eval(&scope, ":front_live_symbol", NULL);
    FRONT_CHECK(front_value(&scope, held) == front_value(&scope, result));
    result = front_eval(&scope, "[:end, :class, :_local9, :UpperCase, :protected]", NULL);
    value = front_value(&scope, result); FRONT_CHECK(rb_type(value, RB_T_ARRAY));
    array = (rb_array *)rb_header_of(value); FRONT_CHECK(array->length == 5);
    FRONT_CHECK(front_symbol(s, array->items[0], "end"));
    FRONT_CHECK(front_symbol(s, array->items[1], "class"));
    FRONT_CHECK(front_symbol(s, array->items[2], "_local9"));
    FRONT_CHECK(front_symbol(s, array->items[3], "UpperCase"));
    FRONT_CHECK(front_symbol(s, array->items[4], "protected"));
    result = front_eval(&scope,
        "def public(); :front_sent; end; "
        "before=public; public=23; [before,public,public()]", NULL);
    array = (rb_array *)rb_header_of(front_value(&scope, result));
    FRONT_CHECK(array->length == 3 && front_symbol(s, array->items[0], "front_sent"));
    FRONT_CHECK(rb_is_fixnum(array->items[1]) && rb_fixnum_get(array->items[1]) == 23);
    FRONT_CHECK(front_symbol(s, array->items[2], "front_sent"));
    result = front_eval(&scope,
        "def protected(); 7; end; reader=proc { protected }; protected=99; "
        "def protected(); 11; end; reader.call", NULL);
    FRONT_CHECK(front_integer(&scope, result) == 11);
    result = front_eval(&scope,
        "def private(x); x; end; private=3; private(\n# argument\n:front_private,\n)", NULL);
    FRONT_CHECK(front_symbol(s, front_value(&scope, result), "front_private"));
    result = front_eval(&scope,
        "def public(a,b,c); [a,b,c]; end; n=0; public(n=n+1,n=n+1,n=n+1)", NULL);
    array = (rb_array *)rb_header_of(front_value(&scope, result));
    FRONT_CHECK(array->length == 3);
    FRONT_CHECK(rb_is_fixnum(array->items[0]) && rb_fixnum_get(array->items[0]) == 1);
    FRONT_CHECK(rb_is_fixnum(array->items[1]) && rb_fixnum_get(array->items[1]) == 2);
    FRONT_CHECK(rb_is_fixnum(array->items[2]) && rb_fixnum_get(array->items[2]) == 3);
    result = front_eval(&scope,
        "def protected(a,b); b; end; protected=:first; "
        "protected(protected=:front_argument,protected)", NULL);
    FRONT_CHECK(front_symbol(s, front_value(&scope, result), "front_argument"));
    held = front_eval(&scope, "saved=:front_closed; proc { saved }", NULL);
    rb_collect(s); rb_collect(s);
    FRONT_CHECK(rb_call(&scope, held, "call", 0, NULL, &result) == RB_OK);
    FRONT_CHECK(front_symbol(s, front_value(&scope, result), "front_closed"));
    FRONT_CHECK(rb_define_native(s, "front_last", front_last, &seen) == RB_OK);
    front_call_source(source, sizeof(source), 128);
    result = front_eval(&scope, source, NULL);
    FRONT_CHECK(seen == 128 && front_symbol(s, front_value(&scope, result), "a127"));
    front_call_source(source, sizeof(source), 129);
    front_error(&scope, source, NULL, RB_CORE_SYNTAX_ERROR);
    front_close(&t, &scope);
}

static void front_syntax(void) {
    static const char *const invalid[] = {
        ":", ": secret", ":1", "protected(:)", "protected(:secret", "protected(,:secret)",
        "protected(:secret,, :other)", "protected(:secret; :other)", "protected(1 + '",
        "class lower < Object; end", "class FrontBad < ; end",
        "class FrontBad < Object < ; end", "class FrontBad < Object, Object; end",
        "class FrontBad < Object 1; end", "class FrontBad < Object;",
        "class FrontBad < Object; end; end", "class FrontBad(); end",
        "class FrontBad < end; end", "class FrontBad < 1+'",
        "class FrontBad < Object; def f(); :; end; end",
        "def f(); class FrontBad < Object; end; end",
        "def f(); proc { class FrontBad; end }; end",
        "seed=99; introduced=:unused; class FrontBad < ; end"
    };
    front_tracker t = {0}; rb_handle_scope scope; rb_state *s = front_open(&t, &scope);
    rb_handle binding = front_eval(&scope, "seed=4; binding", NULL), result;
    char deep[96];
    size_t i;
    /* Public source is length-delimited: NUL is not an operator symbol, and
     * unlike a C string terminator it remains data inside a Ruby literal. */
    {
        static const char bad[]={':','\0'}, good[]="'a\0b'.bytesize";
        FRONT_CHECK(rb_eval(&scope,bad,sizeof(bad),NULL,&result)==RB_EXCEPTION);
        FRONT_CHECK(rb_header_of(front_value(&scope,result))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYNTAX_ERROR]));
        FRONT_CHECK(rb_eval(&scope,good,sizeof(good)-1,NULL,&result)==RB_OK && front_integer(&scope,result)==3);
    }
    for (i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        front_error(&scope, invalid[i], &binding, RB_CORE_SYNTAX_ERROR);
        rb_collect(s);
        result = front_eval(&scope, "seed", &binding);
        FRONT_CHECK(front_integer(&scope, result) == 4);
    }
    for (i = 0; i < 40; ++i) deep[i] = '(';
    memcpy(deep + 40, ":deep", 5);
    for (i = 45; i < 85; ++i) deep[i] = ')';
    deep[85] = 0;
    front_error(&scope, deep, &binding, RB_CORE_SYNTAX_ERROR);
    front_error(&scope, "introduced", &binding, RB_CORE_NO_METHOD_ERROR);
    result = front_eval(&scope, ":front_recovered", &binding);
    FRONT_CHECK(front_symbol(s, front_value(&scope, result), "front_recovered"));
    front_close(&t, &scope);
}

static void front_classes(void) {
    front_tracker t = {0}; rb_handle_scope scope; rb_state *s = front_open(&t, &scope);
    rb_handle result, held;
    result = front_eval(&scope,
        "class FrontParent; def value(); 37; end; end; "
        "parent=FrontParent; class FrontChild < parent; end; "
        "late=8; FrontChild.new.value", NULL);
    FRONT_CHECK(front_integer(&scope, result) == 37);
    result = front_eval(&scope,
        "count=0; picker=proc { |x| count=count+1; FrontParent }; "
        "class FrontOnce < picker.call(count=count+10); end; late=8; count", NULL);
    FRONT_CHECK(front_integer(&scope, result) == 11);
    result = front_eval(&scope,
        "class FrontAssigned < (chosen=FrontParent); end; chosen", NULL);
    held = front_eval(&scope, "FrontParent", NULL);
    FRONT_CHECK(front_value(&scope, result) == front_value(&scope, held));
    result = front_eval(&scope, "class FrontMultiline <\n# superclass\nFrontParent\n(42)\nend", NULL);
    FRONT_CHECK(front_integer(&scope, result) == 42);
    result = front_eval(&scope,
        "def front_outer(); 12; end; front_outer=90; "
        "class FrontScope < Object; before=front_outer; front_outer=2; before+front_outer; end", NULL);
    FRONT_CHECK(front_integer(&scope, result) == 14);
    front_error(&scope, "class FrontWrong < :not_a_class; end", NULL, RB_CORE_TYPE_ERROR);
    result = front_eval(&scope, "class FrontWrong < FrontParent; end; FrontWrong.new.value", NULL);
    FRONT_CHECK(front_integer(&scope, result) == 37);
    result = front_eval(&scope,
        "class FrontInvoke; def invoke(other); other.secret; end; end; "
        "class FrontProtected < FrontInvoke; def secret(); 42; end; protected(:secret); end; "
        "item=FrontProtected.new; item.invoke(item)", NULL);
    FRONT_CHECK(front_integer(&scope, result) == 42);
    front_error(&scope, "FrontInvoke.new.invoke(FrontProtected.new)", NULL, RB_CORE_NO_METHOD_ERROR);
    result = front_eval(&scope, "item=FrontProtected.new; item.invoke(item)", NULL);
    FRONT_CHECK(front_integer(&scope, result) == 42);
    result = front_eval(&scope,
        "class FrontVisibilityList; def first(); 1; end; def second(); 2; end; "
        "private(\n:first,\n:second,\n); public(:first); end; FrontVisibilityList.new.first", NULL);
    FRONT_CHECK(front_integer(&scope, result) == 1);
    front_error(&scope, "FrontVisibilityList.new.second", NULL, RB_CORE_NO_METHOD_ERROR);
    held = front_eval(&scope,
        "class FrontRootBase; def inherited(); :front_inherited; end; end; "
        "class FrontRootChild < FrontRootBase; "
        "def value(); kept=:front_method_symbol; proc { kept }; end; end; FrontRootChild.new.value", NULL);
    rb_collect(s); rb_collect(s);
    FRONT_CHECK(rb_call(&scope, held, "call", 0, NULL, &result) == RB_OK);
    FRONT_CHECK(front_symbol(s, front_value(&scope, result), "front_method_symbol"));
    result = front_eval(&scope, "FrontRootChild.new.inherited", NULL);
    FRONT_CHECK(front_symbol(s, front_value(&scope, result), "front_inherited"));
    front_close(&t, &scope);
}

static void front_failures(void) {
    const char *source =
        /* Grow and rehash the immediate index while nested compilation can
         * still fail. Exercise both the PC map and the final word shrink. */
        "0;1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;"
        "32;33;34;35;36;37;38;39;40;41;42;43;44;45;46;47;48;49;50;51;52;53;54;55;56;57;58;59;60;61;62;63;64;"
        "def front_loop(i); while i<7; i=i+1; end; i; end; "
        "outer=:front_held; class FrontOOMBase; def value(); :front_symbol; end; end; "
        "class FrontOOMChild < parent(outer,proc { :front_nested }); "
        "protected(:value); def value(); proc { :front_body }; end; end; after=:front_after; after;\n"
        "def pattern((a,*tail),(b,c),k: 2); x=defined?(a.to_s); s=\"#{tail[0]}:#{k}\"; "
        "case b; when 1..c then a+=k; end rescue 42; end";
    size_t calls, point;
    {
        front_tracker t = {0}; rb_handle_scope scope; rb_state *s = front_open(&t, &scope);
        rb_handle handle; rb_code *code = NULL;
        rb_value text = rb_string_new(s, source, strlen(source));
        FRONT_CHECK(text != RB_UNDEF && rb_handle_push(&scope, text, &handle) == RB_OK);
        calls = t.calls;
        FRONT_CHECK(rb_compile_text(s, text, NULL, &code) == RB_OK && code);
        calls = t.calls - calls;
        front_close(&t, &scope);
    }
    for (point = 1; point <= calls; ++point) {
        front_tracker t = {0}; rb_handle_scope scope; rb_state *s = front_open(&t, &scope);
        rb_handle handle, result; rb_code *code = NULL;
        rb_value text = rb_string_new(s, source, strlen(source));
        uint32_t roots;
        size_t before;
        FRONT_CHECK(text != RB_UNDEF && rb_handle_push(&scope, text, &handle) == RB_OK);
        roots = s->root_count; t.deny_at = t.calls + point;
        FRONT_CHECK(rb_compile_text(s, text, NULL, &code) == RB_OOM);
        FRONT_CHECK(!code && s->root_count == roots && s->scope_token == scope.token);
        before = t.calls; rb_collect(s); rb_collect(s); FRONT_CHECK(t.calls == before);
        t.deny_at = 0;
        result = front_eval(&scope, "def front_recovery(x); x; end; front_recovery(:front_recovered)", NULL);
        FRONT_CHECK(front_symbol(s, front_value(&scope, result), "front_recovered"));
        front_close(&t, &scope);
    }
    printf("frontend allocation-failure sweep: %zu compilation points passed\n", calls);
}

void rb_test_frontend(void) {
    {
        static const char *const programs[]={
#define GRAMMAR(s) s,
#include "grammar_cases.inc"
#undef GRAMMAR
        };
        size_t i;
        for (i=0;i<sizeof(programs)/sizeof(*programs);++i) {
            front_tracker t={0}; rb_handle_scope scope; front_open(&t,&scope);
            rb_handle out=front_eval(&scope,programs[i],NULL); int64_t n;
            if (rb_get_integer(&scope,out,&n)!=RB_OK || n!=42) {fprintf(stderr,"grammar oracle %zu: %s\n",i+1,programs[i]);FRONT_CHECK(0);}
            front_close(&t,&scope);
        }
    }
    front_metadata();
    front_compile_gc();
    front_symbols();
    front_syntax();
    front_failures();
    front_classes();
    puts("frontend inheritance, Symbols, dispatch, parse order, recovery, and GC: passed");
}
