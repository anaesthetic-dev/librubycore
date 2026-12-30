#include "../src/rb_internal.h"
#include "../tools/test_align.h"
#include <stdio.h>

/* Hand-authored Ruby 3.4.x fixtures. Documentation reference: ruby-doc.org/3.4.1/
 * syntax/{control_expressions,methods}_rdoc.html. No reference interpreter runs. */
#define CONTROL_CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); \
} } while (0)

typedef union control_allocation {
    rb_test_alignment alignment;
    struct { size_t bytes; } info;
} control_allocation;
typedef struct control_tracker { size_t bytes, calls, deny_at; int persistent; } control_tracker;

static void *control_allocate(void *context, void *old, size_t before, size_t after) {
    control_tracker *t = context;
    control_allocation *a = old ? (control_allocation *)old - 1 : NULL, *b;
    CONTROL_CHECK(a ? a->info.bytes == before : before == 0);
    if (!after) {
        if (a) { t->bytes -= before; memset(old, 0xa5, before); free(a); }
        return NULL;
    }
    ++t->calls;
    if (t->deny_at && (t->calls == t->deny_at || (t->persistent && t->calls > t->deny_at))) return NULL;
    CONTROL_CHECK(after <= SIZE_MAX - sizeof(*b));
    b = malloc(sizeof(*b) + after); CONTROL_CHECK(b);
    b->info.bytes = after;
    if (old) memcpy(b + 1, old, before < after ? before : after);
    if (a) { memset(old, 0xa5, before); free(a); }
    t->bytes = t->bytes - before + after;
    return b + 1;
}
static rb_state *control_open(control_tracker *t, rb_handle_scope *scope) {
    rb_config config = {control_allocate, t, 16u * 1024u * 1024u};
    rb_state *s;
    CONTROL_CHECK(rb_open(&config, &s) == RB_OK);
    s->flags |= RB_STRESS;
    CONTROL_CHECK(rb_scope_open(s, scope) == RB_OK);
    return s;
}
static void control_close(control_tracker *t, rb_handle_scope *scope) {
    rb_state *s = scope->state;
    CONTROL_CHECK(s->current->frame_count == 0 && s->current->cont_count == 0);
    CONTROL_CHECK(s->current->value_count == 0 && s->gc.allocated_bytes == t->bytes);
    CONTROL_CHECK(rb_scope_close(scope) == RB_OK);
    rb_close(s); CONTROL_CHECK(t->bytes == 0);
}
static rb_value control_value(rb_handle_scope *scope, rb_handle handle) {
    rb_value value;
    CONTROL_CHECK(rb_handle_get(scope, handle, &value) == RB_OK);
    return value;
}
static void control_report(rb_handle_scope *scope, const char *text, rb_status status) {
    rb_handle error; char message[256]; size_t length;
    fprintf(stderr, "control frontend status %u: %s\n", (unsigned)status, text);
    if (rb_error(scope, &error) == RB_OK &&
        rb_copy_string(scope, error, message, sizeof(message), &length) == RB_OK)
        fprintf(stderr, "%.*s\n", (int)length, message);
}
static rb_handle control_eval(rb_handle_scope *scope, const char *text, const rb_handle *binding) {
    rb_handle result;
    rb_status status = rb_eval(scope, text, strlen(text), binding, &result);
    if (status != RB_OK) control_report(scope, text, status);
    CONTROL_CHECK(status == RB_OK);
    return result;
}
static void control_number(rb_handle_scope *scope, const char *text,
                           const rb_handle *binding, int64_t expected) {
    rb_handle result = control_eval(scope, text, binding);
    int64_t value;
    CONTROL_CHECK(rb_get_integer(scope, result, &value) == RB_OK && value == expected);
}
static void control_error(rb_handle_scope *scope, const char *text,
                          const rb_handle *binding, unsigned klass) {
    rb_handle result; rb_value error;
    rb_state *s = scope->state;
    uint32_t roots = s->root_count;
    rb_status status = rb_eval(scope, text, strlen(text), binding, &result);
    if (status != RB_EXCEPTION) control_report(scope, text, status);
    CONTROL_CHECK(status == RB_EXCEPTION);
    error = control_value(scope, result);
    CONTROL_CHECK(rb_type(error, RB_T_EXCEPTION));
    CONTROL_CHECK(rb_header_of(error)->klass == (rb_class *)rb_header_of(s->core[klass]));
    CONTROL_CHECK(s->root_count == roots + 1 && s->scope_token == scope->token);
    CONTROL_CHECK(s->current->frame_count == 0 && s->current->cont_count == 0);
    CONTROL_CHECK(s->current->transfer.kind == RB_X_NONE);
}
static int control_symbol(rb_state *s, rb_value value, const char *text) {
    uint32_t index;
    rb_name *name;
    CONTROL_CHECK(rb_is_symbol(value));
    index = rb_symbol_index(value);
    CONTROL_CHECK(index < s->symbol_count && s->symbols[index].name);
    CONTROL_CHECK(s->symbols[index].generation == rb_symbol_generation(value));
    name = (rb_name *)s->symbols[index].name;
    return !text || (name->length == strlen(text) && !memcmp(name->bytes, text, name->length));
}
static rb_code *control_compile(rb_handle_scope *scope, const char *text, rb_binding *binding) {
    rb_handle source_root, code_root;
    rb_code *code = NULL;
    rb_value source = rb_string_new(scope->state, text, strlen(text));
    rb_status status;
    CONTROL_CHECK(source != RB_UNDEF && rb_handle_push(scope, source, &source_root) == RB_OK);
    status = rb_compile_text(scope->state, source, binding, &code);
    if (status != RB_OK) control_report(scope, text, status);
    CONTROL_CHECK(status == RB_OK && code);
    CONTROL_CHECK(rb_handle_push(scope, rb_heap_value(code), &code_root) == RB_OK);
    return code;
}
static unsigned control_ops(rb_code *code, unsigned op) {
    uint32_t pc; unsigned count = 0;
    for (pc = 0; pc < code->word_count; pc += 4) if (rb_code_word(code,pc) == op) ++count;
    return count;
}
static rb_site control_site(rb_code *code, uint32_t pc) {
    rb_site site;
    uint32_t offset = rb_code_word(code,pc + (rb_code_word(code,pc) == OP_YIELD ? 2 : 3));
    CONTROL_CHECK(code->metadata_bytes >= sizeof(site));
    CONTROL_CHECK(offset <= code->metadata_bytes - sizeof(site));
    memcpy(&site, code->metadata + offset, sizeof(site));
    return site;
}
static void control_validate(rb_state *s, rb_code *code) {
    uint32_t pc, i;
    CONTROL_CHECK(!(code->word_count % 4) && code->register_count >= code->local_count);
    for (i = 0; i < code->word_count; ++i) CONTROL_CHECK(!(rb_code_word(code,i) & UINT32_C(0x80000000)));
    for (pc = 0; pc < code->word_count; pc += 4) {
        unsigned op = rb_code_word(code,pc);
        if (op == OP_SEND || op == OP_YIELD) {
            rb_site site = control_site(code, pc);
            CONTROL_CHECK(rb_code_word(code,pc+1) < code->register_count);
            CONTROL_CHECK(site.args <= code->register_count);
            if (site.args < code->local_count) {
                CONTROL_CHECK(site.argc == 1);
                CONTROL_CHECK(op == OP_SEND ? !(site.flags & ~(1u|RB_TEXT_CHAIN)) : site.flags == RB_META_YIELD);
                CONTROL_CHECK(rb_code_word(code,pc+1) >= code->local_count);
            }
            CONTROL_CHECK(site.argc <= code->register_count - site.args);
            if (op == OP_YIELD) {
                CONTROL_CHECK(site.flags == RB_META_YIELD && site.selector == 0);
                CONTROL_CHECK(rb_code_word(code,pc+3) == 0);
            } else {
                CONTROL_CHECK(!(site.flags & (RB_META_YIELD | RB_META_CLASS)));
                CONTROL_CHECK(site.selector < code->constant_count);
                CONTROL_CHECK(control_symbol(s, code->constants[site.selector], NULL));
            }
        } else if (op == OP_BREAK || op == OP_NEXT || op == OP_RETURN) {
            CONTROL_CHECK(rb_code_word(code,pc+1) >= code->local_count);
            CONTROL_CHECK(rb_code_word(code,pc+1) < code->register_count);
            CONTROL_CHECK(rb_code_word(code,pc+2) == 0 && rb_code_word(code,pc+3) == 0);
        }
    }
    for (i = 0; i < code->local_count; ++i) CONTROL_CHECK(control_symbol(s, code->local_names[i], NULL));
    for (i = 0; i < code->constant_count; ++i) {
        rb_value value = code->constants[i];
        CONTROL_CHECK(value != RB_UNDEF);
        if (rb_is_symbol(value)) CONTROL_CHECK(control_symbol(s, value, NULL));
        else if (rb_type(value, RB_T_CODE)) control_validate(s, (rb_code *)rb_header_of(value));
    }
}
static unsigned control_sends(rb_state *s, rb_code *code, const char *name) {
    uint32_t pc; unsigned count = 0;
    for (pc = 0; pc < code->word_count; pc += 4) if (rb_code_word(code,pc) == OP_SEND) {
        rb_site site = control_site(code, pc);
        if (control_symbol(s, code->constants[site.selector], name)) ++count;
    }
    return count;
}
static rb_code *control_child(rb_code *code, unsigned op, unsigned ordinal) {
    uint32_t pc, index;
    for (pc = 0; pc < code->word_count; pc += 4) if (rb_code_word(code,pc) == op) {
        if (ordinal--) continue;
        index = rb_code_word(code,pc + (op == OP_DEF ? 3 : 2));
        CONTROL_CHECK(index < code->constant_count && rb_type(code->constants[index], RB_T_CODE));
        return (rb_code *)rb_header_of(code->constants[index]);
    }
    CONTROL_CHECK(0); return NULL;
}
static void control_nil_operand(rb_code *code, unsigned op) {
    uint32_t pc;
    for (pc = 4; pc < code->word_count; pc += 4) if (rb_code_word(code,pc) == op) {
        CONTROL_CHECK(rb_code_word(code,pc-4) == OP_CONST && rb_code_word(code,pc-3) == rb_code_word(code,pc+1));
        CONTROL_CHECK(code->constants[rb_code_word(code,pc-2)] == RB_NIL);
        return;
    }
    CONTROL_CHECK(0);
}

static void control_metadata(void) {
    control_tracker t = {0}; rb_handle_scope scope; rb_state *s = control_open(&t, &scope);
    rb_code *code, *method, *plain, *block;
    uint32_t pc; unsigned zero = 0, one = 0, two = 0;
    code = control_compile(&scope,
        "outer=5; plain=proc { next }; "
        "def control_method(arg); before; value=yield(arg,later=2); yield(arg); yield; yield(); after=3; return; end; "
        "control_method(outer) { |a,b| begin; break a+b; ensure; outer=9; end }; "
        "Fiber.yield(outer); Fiber.current.alive?; tail=1", NULL);
    rb_collect(s); rb_collect(s); control_validate(s, code);
    CONTROL_CHECK(code->local_count == 3 && control_ops(code, OP_YIELD) == 0);
    CONTROL_CHECK(control_sends(s, code, "yield") == 1 && control_sends(s, code, "alive?") == 1);
    plain = control_child(code, OP_PROC, 0); block = control_child(code, OP_PROC, 1);
    CONTROL_CHECK(control_sends(s, code, "proc") == 1 && rb_code_flags(plain) == (C_PROC | C_BLOCK));
    CONTROL_CHECK(rb_code_flags(block) == (C_PROC | C_BLOCK | C_DECOMPOSE | 2u));
    CONTROL_CHECK(rb_code_word(block,0) == OP_DECOMPOSE && rb_code_word(block,1) == block->local_count);
    CONTROL_CHECK(control_ops(plain, OP_NEXT) == 1 && control_ops(block, OP_BREAK) == 1);
    CONTROL_CHECK(block->handler_count == 1 && block->unwind_reserve == 1);
    control_nil_operand(plain, OP_NEXT);
    method = control_child(code, OP_DEF, 0);
    CONTROL_CHECK(rb_code_flags(method) == (C_METHOD | 1u) && method->local_count == 4);
    CONTROL_CHECK(control_symbol(s, method->local_names[2], "later"));
    CONTROL_CHECK(control_sends(s, method, "yield") == 0 && control_sends(s, method, "before") == 1);
    for (pc = 0; pc < method->word_count; pc += 4) if (rb_code_word(method,pc) == OP_YIELD) {
        rb_site site = control_site(method, pc);
        if (site.argc == 0) ++zero;
        else if (site.argc == 1) { CONTROL_CHECK(site.args == 0); ++one; }
        else { CONTROL_CHECK(site.argc == 2); ++two; }
    }
    CONTROL_CHECK(zero == 2 && one == 1 && two == 1);
    control_nil_operand(method, OP_RETURN);
    control_close(&t, &scope);
}

static void control_classification(void) {
    control_tracker t = {0}; rb_handle_scope scope; rb_state *s = control_open(&t, &scope);
    rb_code *code, *plain, *block, *method, *klass;
    rb_handle binding;
    uint32_t pc; unsigned gets = 0;
    code = control_compile(&scope,
        "n; n=1; plain=proc { next n }; target { |n| next n }; "
        "def isolated(); n; yield(); end; class ControlBoundary; n; n=2; end; n", NULL);
    control_validate(s, code);
    CONTROL_CHECK(control_sends(s, code, "n") == 1);
    plain = control_child(code, OP_PROC, 0); block = control_child(code, OP_PROC, 1);
    for (pc = 0; pc < plain->word_count; pc += 4) if (rb_code_word(plain,pc) == OP_GET) {
        CONTROL_CHECK(rb_code_word(plain,pc+2) == 1 && rb_code_word(plain,pc+3) == 0); ++gets;
    }
    CONTROL_CHECK(gets == 1); gets = 0;
    for (pc = 0; pc < block->word_count; pc += 4) if (rb_code_word(block,pc) == OP_GET) {
        CONTROL_CHECK(rb_code_word(block,pc+2) == 0 && rb_code_word(block,pc+3) == 0); ++gets;
    }
    CONTROL_CHECK(gets == 1 && block->local_count == 1);
    method = control_child(code, OP_DEF, 0);
    CONTROL_CHECK(method->local_count == 0 && control_sends(s, method, "n") == 1);
    klass = NULL;
    for (pc = 0; pc < code->word_count; pc += 4) if (rb_code_word(code,pc) == OP_CLASS_EXT) {
        rb_class_site site;
        memcpy(&site, code->metadata + rb_code_word(code,pc+2), sizeof(site));
        klass = (rb_code *)rb_header_of(code->constants[site.body]);
    }
    CONTROL_CHECK(klass && rb_code_flags(klass) == C_CLASS && klass->local_count == 1);
    CONTROL_CHECK(control_sends(s, klass, "n") == 1);
    binding = control_eval(&scope, "seed=4; binding", NULL);
    /* Eval inherits the lexical block for yield, not a surrounding control site. */
    code = control_compile(&scope, "yield(seed); late=9",
                            (rb_binding *)rb_header_of(control_value(&scope, binding)));
    CONTROL_CHECK(rb_code_flags(code) == 0 && control_ops(code, OP_YIELD) == 1);
    control_validate(s, code);
    control_error(&scope, "break seed", &binding, RB_CORE_SYNTAX_ERROR);
    control_error(&scope, "next", &binding, RB_CORE_SYNTAX_ERROR);
    control_error(&scope, "def isolated(); next; end", &binding, RB_CORE_SYNTAX_ERROR);
    control_error(&scope, "class ControlBindingBoundary; break; end", &binding, RB_CORE_SYNTAX_ERROR);
    control_number(&scope, "seed", &binding, 4);
    control_close(&t, &scope);
}

static void control_syntax(void) {
    static const char *const invalid[] = {
        "true ? 1", "false ? : 2", "1 ? 2 :", "self ? 3 : 4 : 5",
        "break", "next", "begin; break; ensure; 1; end", "begin; next; ensure; 1; end",
        "def bad(); break; end", "def bad(); next; end", "class ControlBad; break; end",
        "class ControlBad; next; end", "[1].each { def bad(); next; end }",
        "[1].each { class ControlBad; break; end }", "proc { next }; next", "[1].each {}; break",
        "yield", "proc { yield }", "class ControlBad; yield; end",
        "def bad(); yield { 1 }; end", "def bad(); yield(1) { 2 }; end",
        "def bad(); yield 1 2; end", "def bad(); yield +; end", "def bad(); yield -; end",
        "def bad(); yield(,1); end", "def bad(); yield(1,,2); end", "def bad(); yield(1;2); end",
        "def bad(); yield(; end", "def bad(); yield(1; end", "def bad(); yield=1; end",
        "def bad(); return 1,,2; end", "proc { next 1, }", "[1].each { break 1,(next 2) }",
        "def bad(); return 1,;2; end", "proc { next 1\n,2 }", "proc { next 1,*,2 }",
        "proc { next *[1], }", "def bad(); return(*[1]); end", "proc { next ** }",
        "proc {next x:1}", "proc {break 'x':1}", "def bad(); return 0,**{},1; end", "proc {next 0,x:1,*[]}",
        "proc {next 0,'x':}", "proc {next 0,x?:}", "proc {next 0,**{},}",
        "proc { next(1,2) }", "[1].each { break=1 }", "return,1",
        "n!=", "n!==1", "n! = 1", "n?=1", "n? = 1", "n+=", "n-=", "n||=", "n&&=",
        "self.alive?=1", "self.alive??", "class ControlBad?; end", "class ControlBad!; end",
        "def bad(a?); end", "def bad(a!); end", "def bad(A); end", "def bad(yield); end",
        "def bad(next); end", "def bad(nil); end", "def bad(if); end", "proc { |a?| 1 }",
        "proc { |A| 1 }", "proc { |return| 1 }", "proc { |a,a| 1 }", "ordinary 'unterminated"
    };
    control_tracker t = {0}; rb_handle_scope scope; rb_state *s = control_open(&t, &scope);
    rb_handle binding; rb_binding *b;
    size_t i;
    for (i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        control_error(&scope, invalid[i], NULL, RB_CORE_SYNTAX_ERROR);
        rb_collect(s);
        control_number(&scope, "6+1", NULL, 7);
    }
    control_number(&scope, "x=0; y=(x+=1) == 1 ? x+=2 : x+=10; x*10+y", NULL, 33);
    control_number(&scope, "nil ? missing : 0 ? 42 : missing", NULL, 42);
    control_number(&scope, "x=false || true ? false ? 1 : 2 : 3; x", NULL, 2);
    control_number(&scope, "(true ? :a : :b) == :a ?\n 42 :\n 0", NULL, 42);
    control_number(&scope, "false ? 1:-1", NULL, -1);
    control_number(&scope, "true ? missing : 3 rescue 42", NULL, 42);
    control_number(&scope, "n=0; defined?(true ? n+=1 : n+=2); n", NULL, 0);
    binding = control_eval(&scope, "seed=4; binding", NULL);
    b = (rb_binding *)rb_header_of(control_value(&scope, binding));
    control_error(&scope, "seed=99; introduced=8; n!=", &binding, RB_CORE_SYNTAX_ERROR);
    CONTROL_CHECK(b->names_version == 0 && b->dynamic_locals->live == 0);
    control_number(&scope, "seed", &binding, 4);
    control_error(&scope, "introduced", &binding, RB_CORE_NO_METHOD_ERROR);
    control_close(&t, &scope);
}

static void control_compile_gc(void) {
    control_tracker t = {0}; rb_handle_scope scope; rb_state *s = control_open(&t, &scope);
    char source[24576]; size_t used; int n; unsigned i;
    uint64_t collections;
    rb_code *code;
    n = snprintf(source, sizeof(source),
        "def control_gc?(n); target { |x| keep=proc { next :control_kept! }; "
        "begin; break yield(n,x); ensure; ");
    CONTROL_CHECK(n > 0 && (size_t)n < sizeof(source)); used = (size_t)n;
    for (i = 0; i < 1024; ++i) {
        n = snprintf(source + used, sizeof(source) - used, ":control_gc_%u!;", i);
        CONTROL_CHECK(n > 0 && (size_t)n < sizeof(source) - used); used += (size_t)n;
    }
    n = snprintf(source + used, sizeof(source) - used, "end }; return; end; after=:control_tail?");
    CONTROL_CHECK(n > 0 && (size_t)n < sizeof(source) - used);
    rb_collect(s); collections = s->collections;
    code = control_compile(&scope, source, NULL);
    CONTROL_CHECK(s->collections > collections);
    rb_collect(s); rb_collect(s); control_validate(s, code);
    CONTROL_CHECK(rb_code_flags(control_child(code, OP_DEF, 0)) == (C_METHOD | 1u));
    control_close(&t, &scope);
}

static void control_argument_limit(void) {
    control_tracker t = {0}; rb_handle_scope scope; rb_state *s = control_open(&t, &scope);
    char source[2048]; size_t used; unsigned argc, i; int n;
    for (argc = 128; argc <= 129; ++argc) {
        n = snprintf(source, sizeof(source), "def many(); yield(");
        CONTROL_CHECK(n > 0 && (size_t)n < sizeof(source)); used = (size_t)n;
        for (i = 0; i < argc; ++i) {
            n = snprintf(source + used, sizeof(source) - used, "%s%u", i ? "," : "", i);
            CONTROL_CHECK(n > 0 && (size_t)n < sizeof(source) - used); used += (size_t)n;
        }
        n = snprintf(source + used, sizeof(source) - used, "); end");
        CONTROL_CHECK(n > 0 && (size_t)n < sizeof(source) - used);
        if (argc == 128) {
            rb_code *code = control_compile(&scope, source, NULL), *method = control_child(code, OP_DEF, 0);
            uint32_t pc;
            control_validate(s, code);
            CONTROL_CHECK(control_ops(method, OP_YIELD) == 1);
            for (pc = 0; pc < method->word_count; pc += 4) if (rb_code_word(method,pc) == OP_YIELD)
                CONTROL_CHECK(control_site(method, pc).argc == 128);
        } else control_error(&scope, source, NULL, RB_CORE_SYNTAX_ERROR);
    }
    control_close(&t, &scope);
}

/* Compile-only failures: an accepted void condition can otherwise loop forever. */
static void control_loop_syntax(void) {
    static const char *const invalid[]={
        "while break 1 do; end", "until next(1) do; end", "while redo; end",
        "until break; end", "while next; end", "until redo; end",
        "while begin; break; end do; end", "until begin; next; end; end", "while begin; redo; end; end",
        "until ->() do; true; end.call do; break; end", "while begin; proc do; false; end.call; end do; end",
        "while true 1; end", "while true;", "begin; 1; end until", "for x,y in []; end",
        "for []; end", "for _1 in []; end", "for x\nin []; end", "for x in [1] x; end",
        "for x in begin; break 2; []; end; end", "for x in []; retry; end", "for obj.x in []; end",
        "begin; 1; end until begin; next; end", "begin; def bad(); redo; end; end while false",
        "1 while", "1 until break 7", "1 while begin; next; end", "one(1 while false)", "[1 until true]",
        "def bad(); break; end while false", "proc {redo 1} while false", "(1 until true; break)",
        "while true; next 1,(redo); end", "until nil; break *(redo); end", "while true; redo 1; end",
        "while false; def bad(); break; end; end", "while false; class Bad; next; end; end",
        "proc {def bad(); redo; end}", "proc {class << self; redo; end}", "redo",
        "->(x=(begin; if false; redo; end; 1; end)) {x}", "proc {|k:(begin; redo; 2; end)| k}",
        "proc {|a; a| a}", "proc {|;q,q| q}", "proc {|a;| a}", "->(;_1){2}", "proc {1; ensure; 2}"
    };
    control_tracker t={0}; rb_handle_scope scope; rb_state *s=control_open(&t,&scope); size_t i;
    for (i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
        rb_handle root; rb_code *code=NULL; rb_value source=rb_string_new(s,invalid[i],strlen(invalid[i]));
        CONTROL_CHECK(source!=RB_UNDEF && rb_handle_push(&scope,source,&root)==RB_OK);
        if (rb_compile_text(s,source,NULL,&code)!=RB_EXCEPTION || code) {
            fprintf(stderr,"expected loop SyntaxError: %s\n",invalid[i]); CONTROL_CHECK(0);
        }
        CONTROL_CHECK(rb_type(s->pending_error,RB_T_EXCEPTION) &&
            rb_header_of(s->pending_error)->klass==(rb_class *)rb_header_of(s->core[RB_CORE_SYNTAX_ERROR]));
    }
    control_number(&scope,"while true do; break 42; end",NULL,42);
    { /* These were loop-only syntax errors before block destinations existed. */
        const char *const good[]={"for x in []; proc {redo}; end","begin; proc {redo}; end while false",
            "proc {redo} while false","while true; proc {redo}; end","until true; -> {redo}; end"};
        for (i=0;i<sizeof(good)/sizeof(*good);++i) (void)control_compile(&scope,good[i],NULL);
    }
    {
        static const char suffix[]=" until true";
        char chain[sizeof("break 7")+65*(sizeof(suffix)-1)]="break 7";
        for (i=0;i<64;++i) memcpy(chain+7+i*(sizeof(suffix)-1),suffix,sizeof(suffix));
        CONTROL_CHECK(control_value(&scope,control_eval(&scope,chain,NULL))==RB_NIL);
        memcpy(chain+7+64*(sizeof(suffix)-1),suffix,sizeof(suffix)); control_error(&scope,chain,NULL,RB_CORE_SYNTAX_ERROR);
    }
    control_close(&t,&scope);
}

static void control_pair(rb_handle_scope *scope, const char *source, rb_value a, rb_value b) {
    rb_handle result = control_eval(scope, source, NULL);
    rb_value value = control_value(scope, result);
    rb_array *array;
    CONTROL_CHECK(rb_type(value, RB_T_ARRAY)); array = (rb_array *)rb_header_of(value);
    CONTROL_CHECK(array->length == 2 && array->items[0] == a && array->items[1] == b);
}
static void control_nil_returns(void) {
    static const char *const sources[] = {
        "return", "return()", "return # omitted before newline\n99",
        "def empty(); return end; empty", "def empty(); return; 99; end; empty",
        "def empty(); begin; return ensure; 99; end; end; empty",
        "def empty(); begin; return 99; ensure; return; end; end; empty",
        "def empty(); proc { return }.call; 99; end; empty",
        "proc { next }.call", "proc { next() }.call", "[1].each { break }", "[1].each { break() }",
        "def empty(); yield; end; empty { next }"
    };
    control_tracker t = {0}; rb_handle_scope scope;
    size_t i;
    control_open(&t, &scope);
    for (i = 0; i < sizeof(sources)/sizeof(sources[0]); ++i) {
        rb_handle result = control_eval(&scope, sources[i], NULL);
        CONTROL_CHECK(control_value(&scope, result) == RB_NIL);
    }
    control_close(&t, &scope);
}

static void control_block_execution(void) {
    control_tracker t = {0}; rb_handle_scope scope;
    control_open(&t, &scope);
    control_number(&scope, "proc { next 42; 99 }.call", NULL, 42);
    control_pair(&scope,
        "n=0; v=[1,2,3].each { |x| begin; n=n+x; break n+40; ensure; n=n+10; end }; [v,n]",
        rb_fixnum(41), rb_fixnum(11));
    control_number(&scope,
        "n=0; [1,2,3].each { |x| begin; n=n+x; next n; ensure; n=n+10; end }; n", NULL, 36);
    control_number(&scope,
        "n=0; [1,2].each { |x| begin; n=n+x; [7,8].each { |y| "
        "begin; break y; ensure; n=n+10; end }; n=n+100; next; ensure; n=n+1000; end }; n", NULL, 2223);
    control_number(&scope,
        "n=0; [1,2].each { |x| begin; break 40; ensure; n=n+x; next; end }; n", NULL, 1);
    control_pair(&scope,
        "n=0; v=[1,2].each { |x| begin; next 1; ensure; n=n+x; break 42; end }; [v,n]",
        rb_fixnum(42), rb_fixnum(1));
    control_pair(&scope,
        "def nonlocal(ctx); begin; [1,2].each { |x| begin; return; ensure; ctx.eval('n=n+1'); end }; "
        "ensure; ctx.eval('n=n+10'); end; end; n=0; ctx=binding; v=nonlocal(ctx); [v,n]",
        RB_NIL, rb_fixnum(11));
    control_number(&scope,
        "def parse_order(); 7; end; reader=proc { next parse_order }; parse_order=21; reader.call", NULL, 7);
    control_error(&scope, "proc { break 8 }.call", NULL, RB_CORE_LOCAL_JUMP_ERROR);
    control_error(&scope, "[1].each { proc { break 8 }.call }", NULL, RB_CORE_LOCAL_JUMP_ERROR);
    control_close(&t, &scope);
}

static void control_yield_execution(void) {
    control_tracker t = {0}; rb_handle_scope scope; rb_state *s = control_open(&t, &scope);
    rb_handle held, result; rb_value value; rb_array *array;
    control_number(&scope, "def zero(); yield; end; zero { 42 }", NULL, 42);
    control_number(&scope, "def zero(); yield(); end; zero { 43 }", NULL, 43);
    control_number(&scope, "def two(a,b); yield(a,b); end; two(20,22) { |a,b| a+b }", NULL, 42);
    control_number(&scope,
        "def twice(); a=yield(1); b=yield(2); a+b; end; twice { |n| next n+10 }", NULL, 23);
    control_pair(&scope,
        "n=10; def shadow(); yield(1); end; v=shadow { |n| next n+1 }; [v,n]", rb_fixnum(2), rb_fixnum(10));
    control_pair(&scope,
        "def break_call(ctx); begin; yield(2); 999; ensure; ctx.eval('n=n+100'); end; end; "
        "n=0; ctx=binding; v=break_call(ctx) { |x| begin; break 40+x; ensure; n=n+1; end }; [v,n]",
        rb_fixnum(42), rb_fixnum(101));
    control_number(&scope,
        "def nested_yield(); [1,2].each { |x| yield(x) }; end; n=0; nested_yield { |x| n=n+x }; n", NULL, 3);
    control_number(&scope,
        "def inner(); yield(40); end; def outer(); inner { |n| n+2 }; end; outer { 999 }", NULL, 42);
    control_error(&scope, "def inner(); yield(1); end; def outer(); inner; end; outer { 99 }",
                  NULL, RB_CORE_LOCAL_JUMP_ERROR);
    control_error(&scope, "def absent(); yield; end; absent", NULL, RB_CORE_LOCAL_JUMP_ERROR);
    result = control_eval(&scope,
        "def order(); n=0; yield(n=n+1,n=n+1,n=n+1); end; order { |a,b,c| [a,b,c] }", NULL);
    value = control_value(&scope, result); CONTROL_CHECK(rb_type(value, RB_T_ARRAY));
    array = (rb_array *)rb_header_of(value);
    CONTROL_CHECK(array->length == 3 && array->items[0] == rb_fixnum(1));
    CONTROL_CHECK(array->items[1] == rb_fixnum(2) && array->items[2] == rb_fixnum(3));
    control_pair(&scope, "def missing_arg(); yield(3); end; missing_arg { |a,b| [a,b] }", rb_fixnum(3), RB_NIL);
    held = control_eval(&scope, "def factory(); proc { yield(6) }; end; factory { |x| x+36 }", NULL);
    rb_collect(s); rb_collect(s);
    CONTROL_CHECK(rb_call(&scope, held, "call", 0, NULL, &result) == RB_OK);
    CONTROL_CHECK(control_value(&scope, result) == rb_fixnum(42));
    control_number(&scope, "factory { |x| x+2 }.call { 999 }", NULL, 8);
    held = control_eval(&scope, "def yield_binding(); binding; end; yield_binding { |x| x+9 }", NULL);
    rb_collect(s); rb_collect(s);
    control_number(&scope, "yield(33)", &held, 42);
    control_number(&scope,
        "def yield(); 99; end; def actual_yield(); yield(1); end; actual_yield { |x| x+41 }", NULL, 42);
    control_number(&scope, "self.yield", NULL, 99);
    control_number(&scope,
        "class Proc; def call(); 900; end; end; def direct_yield(); yield(3); end; direct_yield { |x| x+4 }",
        NULL, 7);
    control_close(&t, &scope);
}

static void control_method_names(void) {
    control_tracker t = {0}; rb_handle_scope scope; rb_state *s = control_open(&t, &scope);
    rb_handle result; rb_array *array; rb_value value;
    control_pair(&scope, "def alive?(); true; end; [alive?,self.alive?]", RB_TRUE, RB_TRUE);
    control_number(&scope, "def change!(); 42; end; change!", NULL, 42);
    control_number(&scope, "def next!(); 43; end; next!", NULL, 43);
    control_number(&scope, "def Alive?(); 44; end; Alive?", NULL, 44);
    control_number(&scope, "proc=4; proc", NULL, 4);
    control_number(&scope, "def named(proc); proc; end; named(7)", NULL, 7);
    control_number(&scope, "def with_block(); yield; end; with_block=99; with_block { next 8 }", NULL, 8);
    result = control_eval(&scope, "[:alive?,:change!,:yield,:next]", NULL);
    rb_collect(s); rb_collect(s);
    value = control_value(&scope, result); CONTROL_CHECK(rb_type(value, RB_T_ARRAY));
    array = (rb_array *)rb_header_of(value); CONTROL_CHECK(array->length == 4);
    CONTROL_CHECK(control_symbol(s, array->items[0], "alive?") && control_symbol(s, array->items[1], "change!"));
    CONTROL_CHECK(control_symbol(s, array->items[2], "yield") && control_symbol(s, array->items[3], "next"));
    control_number(&scope,"def proc(); -> {false}; end; n=0; while (proc {true}).call; n=n+1; break; end; n",NULL,0);
    control_close(&t, &scope);
}

static rb_binding *control_snapshot(rb_handle_scope *scope,rb_handle *binding,int bound) {
    if (!bound) return NULL;
    *binding=control_eval(scope,"binding",NULL);
    (void)control_eval(scope,"old0=40; old1=1; old2=1; old3=1; old4=1; old5=1; old6=1; old7=1; old8=1; old9=2",binding);
    return (rb_binding *)rb_header_of(control_value(scope,*binding));
}
static size_t control_failure_source_in(const char *source, rb_status expected,int bound) {
    size_t calls, point; int persistent;
    {
        control_tracker t = {0}; rb_handle_scope scope; rb_state *s = control_open(&t, &scope);
        rb_handle root,b; rb_code *code = NULL; rb_binding *binding=control_snapshot(&scope,&b,bound);
        rb_value text = rb_string_new(s, source, strlen(source));
        CONTROL_CHECK(text != RB_UNDEF && rb_handle_push(&scope, text, &root) == RB_OK);
        calls = t.calls;
        CONTROL_CHECK(rb_compile_text(s, text, binding, &code) == expected);
        calls = t.calls - calls;
        CONTROL_CHECK((code != NULL) == (expected == RB_OK));
        control_close(&t, &scope);
    }
    for (persistent = 0; persistent <= 1; ++persistent) for (point = 1; point <= calls; ++point) {
        control_tracker t = {0}; rb_handle_scope scope; rb_state *s = control_open(&t, &scope);
        rb_handle root,b; rb_code *code = NULL; rb_binding *binding=control_snapshot(&scope,&b,bound);
        rb_value text = rb_string_new(s, source, strlen(source));
        uint32_t roots; size_t before;
        CONTROL_CHECK(text != RB_UNDEF && rb_handle_push(&scope, text, &root) == RB_OK);
        roots = s->root_count; t.deny_at = t.calls + point; t.persistent = persistent;
        CONTROL_CHECK(rb_compile_text(s, text, binding, &code) == RB_OOM);
        CONTROL_CHECK(!code && s->root_count == roots && s->scope_token == scope.token);
        CONTROL_CHECK(s->scope_depth == scope.depth && s->pending_error == s->core[RB_CORE_OOM]);
        before = t.calls; rb_collect(s); rb_collect(s); CONTROL_CHECK(t.calls == before);
        t.deny_at = 0;
        if (bound) {
            CONTROL_CHECK(binding->names_version==10 && binding->dynamic_locals->live==10);
            control_number(&scope,"for old1 in [old9]; fresh=old0+old1; end; fresh",&b,42);
            CONTROL_CHECK(binding->names_version==11);
        } else control_number(&scope, "recovered=40; recovered+2", NULL, 42);
        control_close(&t, &scope);
    }
    return calls * 2;
}
static size_t control_failure_source(const char *text,rb_status expected) { return control_failure_source_in(text,expected,0); }
static void control_failures(void) {
    size_t checked = control_failure_source(
        "outer=:control_held; def control_oom(a); begin; yield(a,:control_arg); return; ensure; yield(); end; end; "
        "control_oom(outer) { |x,y| begin; p=proc { next :control_next }; break x; ensure; outer=:control_ensured; end }; "
        "tail=:control_tail", RB_OK);
    unsigned available;
    checked += control_failure_source("ordinary 'unterminated", RB_EXCEPTION);
    checked += control_failure_source("def invalid(a?); next; end", RB_EXCEPTION);
    checked += control_failure_source("a=0; until a; while true; begin; next a; ensure; redo; end; end; break a; end; late=1", RB_OK);
    checked += control_failure_source("t=[]; r=((begin; t<<1; break t; ensure; t<<2; end) while begin; t.empty?; end until false); late=3",RB_OK);
    checked += control_failure_source("(if true; redo; end while false); break",RB_EXCEPTION);
    checked += control_failure_source("x=(begin; break ['ok']; rescue; retry; ensure; 1; end until begin; false; end); x",RB_OK);
    checked += control_failure_source_in("for old1 in [1]; for y in [old1]; begin; f=proc {old1+y}; redo; rescue=>err; break err; end; end; end",RB_OK,1);
    for (available = 0; available < 3; ++available) {
        control_tracker t = {0}; rb_handle_scope scope; rb_state *s = control_open(&t, &scope);
        rb_handle root; rb_code *code = NULL; uint32_t roots;
        const char *source = "target { next }";
        rb_value text = rb_string_new(s, source, strlen(source));
        CONTROL_CHECK(text != RB_UNDEF && rb_handle_push(&scope, text, &root) == RB_OK);
        roots = s->root_count; s->next_handle_serial = UINT64_MAX - available;
        CONTROL_CHECK(rb_compile_text(s, text, NULL, &code) == RB_LIMIT);
        CONTROL_CHECK(!code && s->root_count == roots && s->scope_token == scope.token);
        rb_collect(s); rb_collect(s);
        control_close(&t, &scope);
    }
    checked += control_failure_source("def cv(a); return a,(break 1,2 while true),a=3,a,[a]; end",RB_OK);
    checked += control_failure_source("proc {next 1,2,;3}",RB_EXCEPTION);
    checked += control_failure_source_in("for x in [old1]; break old1,*[x],(next *[x] while false),*old1; end",RB_OK,1);
    checked += control_failure_source_in("for x in [old1]; break *[x],old1=>x,'a b': old1,**{x:},old9:; end",RB_OK,1);
    checked += control_failure_source_in("->(x=(begin; old0; ensure; old9; end); n) do; begin; redo if x while false; ensure; n=binding; end unless begin; false; ensure; old1; end; rescue=>e; retry; ensure; redo if x==0; end",RB_OK,1);
    checked += control_failure_source_in("(class XrLate; module Inside; ->(v=(begin; redo if false; 2; end)){v}; end; ensure; 1; end if old0) while old9",RB_OK,1);
    checked += control_failure_source("(class XrFree; redo; end if false); 1 while false",RB_EXCEPTION);
    checked += control_failure_source_in("proc do |first,last,;saved| saved=old0; redo if old9; [first,last,saved]; ensure; binding; end",RB_OK,1);
    checked += control_failure_source("proc {|a=1,b,;q| b}",RB_EXCEPTION);
    checked += control_failure_source_in("proc {|_v, f=proc {proc {_v}}, _v=old0;_v| _v=old9; [f.call.call,binding]}",RB_OK,1);
    checked += control_failure_source("->(_x,_x; q,q) { _x }",RB_EXCEPTION);
    { char wide[1024]="f("; size_t at=2; unsigned i;
      for (i=0;i<129;++i) { memcpy(wide+at,"1=>2,",5); at+=5; }
      memcpy(wide+at,"**{})",6); checked+=control_failure_source(wide,RB_OK); }
    printf("control frontend allocation failures: %zu transient/persistent points passed\n", checked);
}

void rb_test_control_frontend(void) {
    control_metadata();
    control_classification();
    control_syntax();
    control_loop_syntax();
    control_compile_gc();
    control_argument_limit();
    control_failures();
    control_nil_returns();
    control_block_execution();
    control_yield_execution();
    control_method_names();
    puts("control frontend grammar, metadata, block scopes, yield, ensure, and recovery: passed");
}
