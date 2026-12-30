#include "../src/rb_internal.h"
#include "../tools/test_align.h"
#include <stdio.h>

/* Hand-authored Ruby 3.4.1 expectations: syntax/{precedence,control_expressions,
 * methods}_rdoc.html. No reference interpreter or generated parser is used. */
#define BF_CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d: branch frontend: %s\n", __FILE__, __LINE__, #c); exit(1); \
} } while (0)

typedef union bf_allocation {
    rb_test_alignment alignment;
    struct { size_t size; } data;
} bf_allocation;
typedef struct bf_tracker { size_t bytes, calls, fail_at; int persistent; } bf_tracker;
typedef struct bf_fixture { bf_tracker heap; rb_state *s; rb_handle_scope scope; } bf_fixture;

static void *bf_allocate(void *context, void *old, size_t before, size_t after) {
    bf_tracker *t = context;
    bf_allocation *a = old ? (bf_allocation *)old - 1 : NULL, *b;
    BF_CHECK(a ? a->data.size == before : before == 0);
    if (!after) {
        if (a) { t->bytes -= before; memset(old, 0xa5, before); free(a); }
        return NULL;
    }
    ++t->calls;
    if (t->fail_at && (t->calls == t->fail_at || (t->persistent && t->calls > t->fail_at))) return NULL;
    BF_CHECK(after <= SIZE_MAX - sizeof(*b));
    b = malloc(sizeof(*b) + after); BF_CHECK(b);
    b->data.size = after; memset(b + 1, 0xcd, after);
    if (a) {
        BF_CHECK((void *)(b + 1) != old);
        memcpy(b + 1, old, before < after ? before : after);
        memset(old, 0xa5, before); free(a);
    }
    t->bytes = t->bytes - before + after;
    return b + 1;
}
static void bf_open(bf_fixture *f) {
    rb_config config = {bf_allocate, &f->heap, 16u * 1024u * 1024u};
    rb_value collect;
    memset(f, 0, sizeof(*f));
    BF_CHECK(rb_open(&config, &f->s) == RB_OK);
    f->s->flags |= RB_STRESS;
    BF_CHECK(rb_scope_open(f->s, &f->scope) == RB_OK);
    collect = rb_intern(f->s, "branch_collect", 14);
    BF_CHECK(collect != RB_UNDEF && rb_define(f->s, (rb_class *)rb_header_of(f->s->core[RB_CORE_OBJECT]),
                                             collect, NULL, B_GC) == RB_OK);
}
static void bf_close(bf_fixture *f) {
    BF_CHECK(!f->s->current->frame_count && !f->s->current->cont_count && !f->s->current->value_count);
    BF_CHECK(!f->s->current->open_upvalues && f->s->current->transfer.kind == RB_X_NONE);
    BF_CHECK(f->s->gc.allocated_bytes == f->heap.bytes);
    BF_CHECK(rb_scope_close(&f->scope) == RB_OK);
    rb_close(f->s); BF_CHECK(!f->heap.bytes);
}
static rb_handle bf_root(bf_fixture *f, rb_value value) {
    rb_handle h;
    BF_CHECK(value != RB_UNDEF && rb_handle_push(&f->scope, value, &h) == RB_OK);
    return h;
}
static rb_value bf_value(bf_fixture *f, rb_handle h) {
    rb_value value;
    BF_CHECK(rb_handle_get(&f->scope, h, &value) == RB_OK);
    return value;
}
static void bf_report(bf_fixture *f, const char *source, rb_status status) {
    rb_handle h; char text[192]; size_t length;
    fprintf(stderr, "branch frontend status %u: %s\n", (unsigned)status, source);
    if (rb_error(&f->scope, &h) == RB_OK &&
        rb_copy_string(&f->scope, h, text, sizeof(text), &length) == RB_OK)
        fprintf(stderr, "%.*s\n", (int)length, text);
}
static rb_handle bf_eval(bf_fixture *f, const char *source, const rb_handle *binding) {
    rb_handle h;
    rb_status status = rb_eval(&f->scope, source, strlen(source), binding, &h);
    if (status != RB_OK) bf_report(f, source, status);
    BF_CHECK(status == RB_OK); return h;
}
static void bf_number(bf_fixture *f, const char *source, const rb_handle *binding, int64_t expected) {
    rb_handle h = bf_eval(f, source, binding);
    int64_t number;
    BF_CHECK(rb_get_integer(&f->scope, h, &number) == RB_OK && number == expected);
}
static void bf_values(bf_fixture *f, const char *source, const rb_value *expected, uint32_t count) {
    rb_value value = bf_value(f, bf_eval(f, source, NULL));
    rb_array *a; uint32_t i;
    BF_CHECK(rb_type(value, RB_T_ARRAY)); a = (rb_array *)rb_header_of(value);
    BF_CHECK(a->length == count);
    for (i = 0; i < count; ++i) BF_CHECK(a->items[i] == expected[i]);
}
static void bf_error(bf_fixture *f, const char *source, const rb_handle *binding, unsigned klass) {
    rb_handle h; rb_value value;
    uint32_t roots = f->s->root_count;
    rb_status status = rb_eval(&f->scope, source, strlen(source), binding, &h);
    if (status != RB_EXCEPTION) bf_report(f, source, status);
    BF_CHECK(status == RB_EXCEPTION);
    value = bf_value(f, h);
    if (!rb_type(value, RB_T_EXCEPTION) ||
        rb_header_of(value)->klass != (rb_class *)rb_header_of(f->s->core[klass]))
        bf_report(f, source, status);
    BF_CHECK(rb_type(value, RB_T_EXCEPTION));
    BF_CHECK(rb_header_of(value)->klass == (rb_class *)rb_header_of(f->s->core[klass]));
    BF_CHECK(f->s->root_count == roots + 1 && f->s->scope_token == f->scope.token);
    BF_CHECK(!f->s->current->frame_count && !f->s->current->cont_count);
}
static int bf_symbol(rb_state *s, rb_value symbol, const char *text) {
    uint32_t index; rb_name *name;
    BF_CHECK(rb_is_symbol(symbol)); index = rb_symbol_index(symbol);
    BF_CHECK(index < s->symbol_count && s->symbols[index].name);
    BF_CHECK(s->symbols[index].generation == rb_symbol_generation(symbol));
    name = (rb_name *)s->symbols[index].name;
    return !text || (name->length == strlen(text) && !memcmp(name->bytes, text, name->length));
}
static rb_code *bf_compile(bf_fixture *f, const char *source) {
    rb_value text = rb_string_new(f->s, source, strlen(source));
    rb_code *code = NULL; rb_status status;
    (void)bf_root(f, text);
    status = rb_compile_text(f->s, text, NULL, &code);
    if (status != RB_OK) bf_report(f, source, status);
    BF_CHECK(status == RB_OK && code); (void)bf_root(f, rb_heap_value(code));
    return code;
}
static unsigned bf_validate(rb_state *s, rb_code *code) {
    uint32_t pc, i; unsigned branches = 0;
    BF_CHECK(code->word_count && !(code->word_count % 4));
    BF_CHECK(code->register_count > code->local_count);
    for (i = 0; i < code->word_count; ++i) BF_CHECK(!(rb_code_word(code,i) & UINT32_C(0x80000000)));
    for (pc = 0; pc < code->word_count; pc += 4) {
        unsigned op = rb_code_word(code,pc);
        uint32_t a = rb_code_word(code,pc+1), b = rb_code_word(code,pc+2), d = rb_code_word(code,pc+3);
        if (op == OP_JUMP || op == OP_BRANCH_FALSE || op == OP_BRANCH_TRUE) {
            BF_CHECK(b > pc && b < code->word_count && !(b % 4) && d == 0);
            BF_CHECK(op == OP_JUMP ? a == 0 : a < code->register_count);
            ++branches;
        } else if (op == OP_ENTER || op == OP_END_ENSURE || op == OP_LEAVE) {
            BF_CHECK(a < code->handler_count);
            if (op == OP_LEAVE) BF_CHECK(b < code->register_count && d < code->register_count);
        } else {
            BF_CHECK((a >= code->local_count || op == OP_SEND) && a < code->register_count);
            if (op == OP_SEND && a < code->local_count) {
                rb_site site;
                BF_CHECK(d < code->metadata_bytes && d % sizeof(site) == 0);
                memcpy(&site,code->metadata+d,sizeof(site));
                BF_CHECK(!(site.flags & ~1u) && site.argc <= 1 && site.args >= code->local_count);
            }
            if (op == OP_MOVE || op == OP_SEND || op == OP_ARRAY) BF_CHECK(b < code->register_count);
        }
    }
    BF_CHECK(!(code->metadata_bytes % sizeof(rb_site)));
    for (i = 0; i < code->metadata_bytes; i += sizeof(rb_site)) {
        rb_site site; memcpy(&site, code->metadata + i, sizeof(site));
        if (site.flags & RB_META_CLASS) {
            rb_class_site klass; memcpy(&klass, code->metadata + i, sizeof(klass));
            BF_CHECK(klass.name < code->constant_count && klass.body < code->constant_count);
            BF_CHECK(rb_type(code->constants[klass.body], RB_T_CODE));
            if (klass.flags & 1u) BF_CHECK(klass.superclass < code->register_count);
        } else {
            BF_CHECK(site.args <= code->register_count);
            if (site.args < code->local_count) BF_CHECK(site.argc == 1 && !(site.flags & ~1u));
            BF_CHECK(site.argc <= code->register_count - site.args);
            if (!(site.flags & RB_META_YIELD)) {
                BF_CHECK(site.selector < code->constant_count);
                BF_CHECK(bf_symbol(s, code->constants[site.selector], NULL));
            }
        }
    }
    for (i = 0; i < code->handler_count; ++i) {
        rb_handler *h = &code->handlers[i];
        BF_CHECK(h->entry_pc < h->resume_pc && h->resume_pc < code->word_count);
        BF_CHECK(!(h->entry_pc % 4) && !(h->resume_pc % 4));
        BF_CHECK(h->next == RB_NO_INDEX || h->next < code->handler_count);
    }
    for (i = 0; i < code->local_count; ++i) BF_CHECK(bf_symbol(s, code->local_names[i], NULL));
    for (i = 0; i < code->constant_count; ++i) {
        rb_value v = code->constants[i]; BF_CHECK(v != RB_UNDEF);
        if (rb_is_symbol(v)) BF_CHECK(bf_symbol(s, v, NULL));
        else if (rb_type(v, RB_T_CODE)) branches += bf_validate(s, (rb_code *)rb_header_of(v));
    }
    return branches;
}
static unsigned bf_sends(rb_state *s, rb_code *code, const char *name) {
    uint32_t pc; unsigned count = 0;
    for (pc = 0; pc < code->word_count; pc += 4) if (rb_code_word(code,pc) == OP_SEND) {
        rb_site site; memcpy(&site, code->metadata + rb_code_word(code,pc+3), sizeof(site));
        if (bf_symbol(s, code->constants[site.selector], name)) ++count;
    }
    return count;
}

static void bf_metadata(void) {
    bf_fixture f; rb_code *code, *child = NULL; uint32_t i; unsigned children = 0, captures = 0;
    bf_open(&f);
    code = bf_compile(&f,
        "before; if false then before=1; elsif before then arm=2; else arm; end; "
        "reader=proc { || unless before then inner=3 else before end }; late=4; tail=5; before");
    rb_collect(f.s); rb_collect(f.s);
    /* Two nonterminal arms still jump to the join. The nested unless
     * finishes each arm directly, leaving just its conditional branch. */
    BF_CHECK(bf_validate(f.s, code) == 5 && rb_code_flags(code) == 0 && code->local_count == 5);
    BF_CHECK(bf_sends(f.s, code, "before") == 1 && bf_sends(f.s, code, "arm") == 0);
    for (i = 0; i < code->constant_count; ++i) if (rb_type(code->constants[i], RB_T_CODE)) {
        child = (rb_code *)rb_header_of(code->constants[i]); ++children;
    }
    BF_CHECK(children == 1 && child && rb_code_flags(child) == (C_PROC | C_BLOCK) && child->local_count == 1);
    BF_CHECK(bf_validate(f.s, child)==1);
    BF_CHECK(bf_symbol(f.s, child->local_names[0], "inner") && bf_sends(f.s, child, "before") == 0);
    for (i = 0; i < child->word_count; i += 4) if (rb_code_word(child,i) == OP_GET) {
        BF_CHECK(rb_code_word(child,i+2) == 1 && rb_code_word(child,i+3) == 0); ++captures;
    }
    BF_CHECK(captures == 2);
    {
        const char *chain="a=1; b=nil; c=0; d=false; if ((a && b) || c) && d; 0; else; 42; end";
        code=bf_compile(&f,chain);
        BF_CHECK(bf_validate(f.s,code)==4);
        for (i=0;i<code->word_count;i+=4) BF_CHECK(rb_code_word(code,i)!=OP_MOVE);
        bf_number(&f,chain,NULL,42);
    }
    code = bf_compile(&f,
        "x=1; y=2; z=3; a=if x==y || x!=y && x<y then x<=y else x>y end; "
        "b=unless x>=y then target << x+y else target.[](x) end; target[y]; tail=9");
    BF_CHECK(bf_validate(f.s, code) >= 6);
    {
        static const char *const names[] = {"==", "!=", "<", "<=", ">", ">=", "<<", "+"};
        for (i = 0; i < sizeof(names)/sizeof(names[0]); ++i) BF_CHECK(bf_sends(f.s, code, names[i]) == 1);
        BF_CHECK(bf_sends(f.s, code, "[]") == 2);
        BF_CHECK(!bf_sends(f.s, code, "&&") && !bf_sends(f.s, code, "||"));
    }
    bf_close(&f);
}

static void bf_expressions(void) {
    static const struct { const char *source; int expected; } cases[] = {
        {"if true then 42 else raise('wrong arm') end", 42},
        {"if false then 1 elsif nil then 2 elsif 0 then 42 else 3 end", 42},
        {"unless false then 42 else 3 end", 42},
        {"unless true; 3; else 42; end", 42},
        {"if '' then 42 else 0 end", 42}, {"if [] then 42 else 0 end", 42},
        {"if Object.new then 42 else 0 end", 42},
        {"r=\nif\nfalse\nthen 1\nelsif true; then 42\nelse 2\nend\nr", 42},
        {"(if false then 1 else 40 end)+2", 42},
        {"def take(x); x; end; take(if true then 42 else 1 end)", 42},
        {"if (unless true then false else true end) then 42 else 1 end", 42},
        {"false && true || 42", 42}, {"nil || false || 42", 42},
        {"i=0; p=proc {i=i+1; i==2}; if ((p.call && p.call) || p.call) && 0; i+40; else; 0; end", 42},
        {"x=0; if (v=(nil || 40) && 42); x=v; end; x",42},
        {"n=0; while n<4 && n!=2 && true; n=n+1; end; n+40",42},
        {"v=nil || 1+1<3 == true && 42; v", 42},
        {"0 && 42", 42}, {"'' && 42", 42}, {"[] && 42", 42},
        {"true &&\n# continuation\n42", 42}, {"false ||\n42", 42},
        {"n=0; if (n=n+1) then n=n+10 elsif (n=n+100) then 0 end; n", 11},
        {"n=0; v=if false then 1 elsif (n=n+1) then n+40 elsif (n=n+100) then 2 end; n+v", 42},
        {"class BranchParent; def value(); 42; end; end; "
         "class BranchChild < (if true then BranchParent else Object end); end; BranchChild.new.value", 42},
        {"if ('a'+'bc').bytesize == 3 then 42 else 1 end", 42},
        {"a=[]; a << 1+2 << 4-1; a[0]+a[1]", 6},
        {"a=[1,42]; a[-1]", 42}, {"[1][99] || 42", 42}
    };
    static const char *const empty[] = {
        "if nil then 1 end", "if false; 1; end", "if true then else 1 end",
        "if false then elsif false then else end", "unless 0 then 1 end", "unless false then end"
    };
    bf_fixture f; size_t i; rb_value value; rb_array *a;
    bf_open(&f);
    for (i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) bf_number(&f, cases[i].source, NULL, cases[i].expected);
    for (i = 0; i < sizeof(empty)/sizeof(empty[0]); ++i) BF_CHECK(bf_value(&f, bf_eval(&f, empty[i], NULL)) == RB_NIL);
    bf_values(&f, "[false && missing, nil && missing, true || missing, 1<2, 1<=1, 2>1, 2>=2, 1==1, 1!=2]",
              (const rb_value[]){RB_FALSE,RB_NIL,RB_TRUE,RB_TRUE,RB_TRUE,RB_TRUE,RB_TRUE,RB_TRUE,RB_TRUE}, 9);
    bf_values(&f, "n=0; a=proc { n=n+1; false }; b=proc { n=n+10; 42 }; "
              "x=a.call && b.call; y=a.call || b.call; [x,y,n]",
              (const rb_value[]){RB_FALSE,rb_fixnum(42),rb_fixnum(12)}, 3);
    value = bf_value(&f, bf_eval(&f, "a=[]; b=[]; [a,b,a||b,a&&b,false||a,0||b,' '||b]", NULL));
    BF_CHECK(rb_type(value, RB_T_ARRAY)); a = (rb_array *)rb_header_of(value);
    BF_CHECK(a->length == 7 && a->items[0] != a->items[1]);
    BF_CHECK(a->items[2] == a->items[0] && a->items[3] == a->items[1] && a->items[4] == a->items[0]);
    BF_CHECK(a->items[5] == rb_fixnum(0) && rb_type(a->items[6], RB_T_STRING));
    bf_values(&f, "a=[]; v=a << 1 == a; [v,a[0]]", (const rb_value[]){RB_TRUE,rb_fixnum(1)}, 2);
    bf_close(&f);
}

static void bf_dispatch(void) {
    bf_fixture f; rb_value expected[16]; unsigned i;
    bf_open(&f);
    for (i = 0; i < 16; ++i) expected[i] = rb_fixnum((int64_t)(i % 8 + 1) * 11);
    bf_values(&f,
        "class BranchOps; def ==(x); x+10; end; def !=(x); x+20; end; "
        "def <(x); x+30; end; def <=(x); x+40; end; def >(x); x+50; end; "
        "def >=(x); x+60; end; def <<(x); x+70; end; def [](x); x+80; end; end; p=BranchOps.new; "
        "[p==1,p!=2,p<3,p<=4,p>5,p>=6,p<<7,p[8],"
        "p.==(1),p.!=(2),p.<(3),p.<=(4),p.>(5),p.>=(6),p.<<(7),p.[](8)]", expected, 16);
    bf_values(&f,
        "p=BranchOps.new; work=proc { p==1 }; a=work.call; "
        "class BranchOps; def ==(x); x+100; end; end; [a,work.call]",
        (const rb_value[]){rb_fixnum(11),rb_fixnum(101)}, 2);
    bf_number(&f,
        "class BranchIndex; def [](a,b); a+b; end; end; n=0; "
        "p=proc { n=n+1; BranchIndex.new }; v=p.call[n=n+10,n=n+100]; v+n", NULL, 233);
    bf_number(&f,
        "class BranchIndex; def [](x); yield(x); end; end; BranchIndex.new.[](40) { |x| x+2 }", NULL, 42);
    bf_number(&f,
        "class BranchZero; def [](); 42; end; end; BranchZero.new[]", NULL, 42);
    bf_number(&f,
        "class BranchPrecedence; def <(x); x[0]; end; end; BranchPrecedence.new < [] << 42", NULL, 42);
    bf_values(&f,
        "n=0; p=proc { n=n+1; BranchOps.new }; a=proc { n=n+10; 1 }; v=p.call!=a.call; [v,n]",
        (const rb_value[]){rb_fixnum(21),rb_fixnum(11)}, 2);
    bf_close(&f);
}

static void bf_scopes_and_control(void) {
    bf_fixture f; rb_handle binding, held, result;
    bf_open(&f);
    bf_values(&f,
        "def earlier(); 7; end; first=earlier; if false then earlier=9; end; "
        "unless true then other=1; end; false && skipped=2; true || omitted=3; [first,earlier,other,skipped,omitted]",
        (const rb_value[]){rb_fixnum(7),RB_NIL,RB_NIL,RB_NIL,RB_NIL}, 5);
    bf_values(&f, "a=false || b=42; c=true && d=40+2; [a,b,c,d]",
              (const rb_value[]){rb_fixnum(42),rb_fixnum(42),rb_fixnum(42),rb_fixnum(42)}, 4);
    bf_values(&f,
        "n=5; p=proc { |n| if false then local=7 end; [n,local] }; a=p.call(9); [a[0],a[1],n]",
        (const rb_value[]){rb_fixnum(9),RB_NIL,rb_fixnum(5)}, 3);
    held = bf_eval(&f, "if true then cell=40; proc { cell=cell+1 } else nil end", NULL);
    rb_collect(f.s); rb_collect(f.s);
    BF_CHECK(rb_call(&f.scope, held, "call", 0, NULL, &result) == RB_OK && bf_value(&f, result) == rb_fixnum(41));
    BF_CHECK(rb_call(&f.scope, held, "call", 0, NULL, &result) == RB_OK && bf_value(&f, result) == rb_fixnum(42));
    binding = bf_eval(&f, "seed=4; binding", NULL);
    BF_CHECK(bf_value(&f, bf_eval(&f, "if false then added=99; seed=100; end; added", &binding)) == RB_NIL);
    bf_number(&f, "seed", &binding, 4);
    bf_number(&f, "added=40; unless added==0 then added+2 else 0 end", &binding, 42);
    bf_error(&f, "if false then hidden=1 end; def isolated(); hidden; end; isolated", NULL, RB_CORE_NO_METHOD_ERROR);
    bf_error(&f, "if false then class BranchNotEntered; end; end; BranchNotEntered", NULL, RB_CORE_NAME_ERROR);
    bf_values(&f,
        "n=0; v=if true then begin; 42; ensure; unless true then 99 else n=n+1 end; end else 0 end; [v,n]",
        (const rb_value[]){rb_fixnum(42),rb_fixnum(1)}, 2);
    bf_number(&f, "n=0; if false then begin; 1; ensure; n=n+100; end; end; n", NULL, 0);
    bf_number(&f,
        "n=0; if begin; false; ensure; n=n+1; end then 0 else n=n+41 end; n", NULL, 42);
    bf_values(&f,
        "def branch_exit(ctx); begin; if false then 0 elsif true then return 42 else 1 end; "
        "ensure; ctx.eval('n=n+1'); end; end; n=0; v=branch_exit(binding); [v,n]",
        (const rb_value[]){rb_fixnum(42),rb_fixnum(1)}, 2);
    bf_values(&f,
        "n=0; v=[1,2,3].each { |x| begin; if x<2 then next elsif x==2 then break x+40 else 0 end; "
        "ensure; n=n+10; end }; [v,n]", (const rb_value[]){rb_fixnum(42),rb_fixnum(20)}, 2);
    bf_values(&f,
        "def empty_branch(); if true then return elsif true then 1 else 2 end; end; "
        "[empty_branch,proc { if true then next else 1 end }.call,[1].each { unless false then break else 1 end }]",
        (const rb_value[]){RB_NIL,RB_NIL,RB_NIL}, 3);
    bf_number(&f, "def choose_block(x); if x then yield(40) else 0 end; end; choose_block(true) { |x| x+2 }", NULL, 42);
    bf_number(&f, "f=Fiber.new { if Fiber.yield(1) then 0 else 42 end }; f.resume; branch_collect(); f.resume(false)", NULL, 42);
    bf_close(&f);
}

static void bf_syntax(void) {
    static const char *const invalid[] = {
        "if", "if true", "if true 1 end", "if true end", "if then 1 end", "if true then 1",
        "if true then 1 else 2 else 3 end", "if true then 1 else 2 elsif true then 3 end",
        "elsif true then 1 end", "else", "then", "unless false 1 end",
        "unless false then 1 elsif true then 2 end", "if true do 1 end",
        "if true then 1 ensure 2 end", "begin; if true then 1; ensure; 2; end",
        "if true then proc { 1 } }", "if true then break end", "unless false then next end",
        "if true then yield end", "def f(); if true then class BranchBad; end; end; end",
        "1 if", "1 unless (redo)", "return if true then 1", "proc { next if }",
        "true &&", "|| true", "true &", "true |", "a&&=;1", "a||=;1",
        "1==", "1<", "1<=", "1!==2", "1====2", "1<>2", "1=>2", "1<a=2",
        "1==1==true", "1!=2!=false", "a[1]=", "a.[]=(1,,2)", "a[1..2..3]", "a[1;2]",
        "a[1", "a[,1]", "a[1,,2]", "def []=(,x); end", "def &&(x); end", "def ||(x); end",
        "def [x](v); end", "self.&&", "self.====(1)", "def <=(if); end"
    };
    bf_fixture f; rb_handle binding; size_t i;
    bf_open(&f);
    for (i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) bf_error(&f, invalid[i], NULL, RB_CORE_SYNTAX_ERROR);
    binding = bf_eval(&f, "seed=4; binding", NULL);
    bf_error(&f, "seed=99; if false then introduced=8; else 1 else 2 end", &binding, RB_CORE_SYNTAX_ERROR);
    bf_number(&f, "seed", &binding, 4);
    bf_error(&f, "introduced", &binding, RB_CORE_NO_METHOD_ERROR);
    bf_number(&f, "if false then 1 elsif true then 42 end", NULL, 42);
    bf_close(&f);
}

static void bf_nested_gc(void) {
    bf_fixture f; char source[24576]; size_t used; unsigned i; int n;
    uint64_t collections; rb_code *code; rb_handle held, result;
    bf_open(&f);
    n = snprintf(source, sizeof(source),
        "class BranchGC; def build(flag); outer=:branch_gc_kept; proc { || begin; if flag then ");
    BF_CHECK(n > 0 && (size_t)n < sizeof(source)); used = (size_t)n;
    for (i = 0; i < 1024; ++i) {
        n = snprintf(source + used, sizeof(source) - used, ":branch_gc_%u;", i);
        BF_CHECK(n > 0 && (size_t)n < sizeof(source) - used); used += (size_t)n;
    }
    n = snprintf(source + used, sizeof(source) - used,
        "nil || proc { outer }; elsif false then skipped=:branch_gc_skipped; "
        "else proc { :branch_gc_else } end; ensure; if true then branch_collect() else nil end; end }; "
        "end; end; BranchGC.new.build(true).call");
    BF_CHECK(n > 0 && (size_t)n < sizeof(source) - used);
    rb_collect(f.s); collections = f.s->collections;
    code = bf_compile(&f, source); BF_CHECK(f.s->collections > collections);
    rb_collect(f.s); rb_collect(f.s); BF_CHECK(bf_validate(f.s, code) >= 7);
    held = bf_eval(&f, source, NULL); rb_collect(f.s); rb_collect(f.s);
    BF_CHECK(rb_call(&f.scope, held, "call", 0, NULL, &result) == RB_OK);
    BF_CHECK(bf_symbol(f.s, bf_value(&f, result), "branch_gc_kept"));
    n = snprintf(source, sizeof(source), "answer=if false then 0 "); used = (size_t)n;
    for (i = 0; i < 192; ++i) {
        n = snprintf(source + used, sizeof(source) - used, "elsif false then local%u=:arm%u; ", i, i);
        BF_CHECK(n > 0 && (size_t)n < sizeof(source) - used); used += (size_t)n;
    }
    n = snprintf(source + used, sizeof(source) - used, "elsif true then 42 else 0 end; tail=1; answer");
    BF_CHECK(n > 0 && (size_t)n < sizeof(source) - used);
    code = bf_compile(&f, source); BF_CHECK(code->local_count == 194 && bf_validate(f.s, code) == 388);
    bf_number(&f, source, NULL, 42);
    bf_close(&f);
}

static size_t bf_failure_source(const char *source, rb_status expected) {
    bf_fixture f; rb_code *code = NULL; rb_value text;
    size_t calls, point; int persistent;
    bf_open(&f); text = rb_string_new(f.s, source, strlen(source)); (void)bf_root(&f, text);
    calls = f.heap.calls;
    BF_CHECK(rb_compile_text(f.s, text, NULL, &code) == expected);
    calls = f.heap.calls - calls; BF_CHECK((code != NULL) == (expected == RB_OK)); bf_close(&f);
    for (persistent = 0; persistent <= 1; ++persistent) for (point = 1; point <= calls; ++point) {
        uint32_t roots; size_t before;
        bf_open(&f); text = rb_string_new(f.s, source, strlen(source)); (void)bf_root(&f, text);
        roots = f.s->root_count; f.heap.fail_at = f.heap.calls + point; f.heap.persistent = persistent;
        BF_CHECK(rb_compile_text(f.s, text, NULL, &code) == RB_OOM && !code);
        BF_CHECK(f.s->root_count == roots && f.s->scope_token == f.scope.token && f.s->scope_depth == f.scope.depth);
        BF_CHECK(f.s->pending_error == f.s->core[RB_CORE_OOM]);
        before = f.heap.calls; rb_collect(f.s); rb_collect(f.s); BF_CHECK(f.heap.calls == before);
        f.heap.fail_at = 0;
        bf_number(&f, "a=if false then missed=1 elsif true && 0 then 40 else 0 end; unless false then a+2 else 1 end", NULL, 42);
        bf_close(&f);
    }
    return calls * 2;
}
static void bf_failures(void) {
    size_t checked = bf_failure_source(
        "seed=:branch_oom; answer=if false && (untaken=1) then seed "
        "elsif true || (other=2) then proc { |x| begin; unless x then seed else x end; "
        "ensure; seed=:branch_ensured; end } else :branch_else end; "
        "class BranchOOM; def [](x); if x>=1 then x else nil end; end; def <<(x); x; end; end; "
        "tail=BranchOOM.new[1]; answer.call(tail)", RB_OK);
    checked += bf_failure_source("if value 'unterminated", RB_EXCEPTION);
    checked += bf_failure_source("class BranchBroken; def [](x); if x then 1 else 2", RB_EXCEPTION);
    printf("branch frontend allocation failures: %zu transient/persistent points passed\n", checked);
}

void rb_test_branch_frontend(void) {
    bf_metadata(); bf_syntax(); bf_failures(); bf_nested_gc();
    bf_expressions(); bf_dispatch(); bf_scopes_and_control();
    puts("branch frontend conditionals, short circuit, operator dispatch, indexing, parse order, GC, and recovery: passed");
}
