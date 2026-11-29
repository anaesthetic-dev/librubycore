#include "../src/rb_internal.h"
#include "../tools/test_align.h"
#include "packed_word.h"
#include <stdio.h>

/* Documentation reference: Ruby 3.4 syntax/modules_and_classes and
 * ruby-doc.org/3.4.1/Module.html. No reference interpreter is executed.
 * Inherited visibility forwarding, same-visibility no-ops, and lexical
 * visibility snapshots are hand-authored expectations pending patch-pinned
 * reference observations. These fixtures cover ordinary inheritance only. */
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
typedef union lookup_allocation {
    rb_test_alignment alignment;
    struct { size_t bytes; } data;
} lookup_allocation;
typedef struct lookup_tracker { size_t bytes, calls, fail_at; } lookup_tracker;

static void *lookup_allocate(void *context, void *old, size_t before, size_t after) {
    lookup_tracker *t = context;
    lookup_allocation *a = old ? (lookup_allocation *)old - 1 : NULL, *b;
    if (a) CHECK(a->data.bytes == before);
    if (!after) {
        if (a) { t->bytes -= before; memset(old, 0xa5, before); free(a); }
        return NULL;
    }
    ++t->calls;
    if (t->fail_at && t->calls >= t->fail_at) return NULL;
    CHECK(after <= SIZE_MAX - sizeof(*b));
    b = malloc(sizeof(*b) + after); CHECK(b);
    b->data.bytes = after;
    if (old) memcpy(b + 1, old, before < after ? before : after);
    if (a) { memset(old, 0xa5, before); free(a); }
    t->bytes = t->bytes - before + after;
    return b + 1;
}
static rb_state *lookup_open(lookup_tracker *t, rb_handle_scope *scope) {
    rb_config config = {lookup_allocate, t, 16u * 1024u * 1024u};
    rb_state *s;
    CHECK(rb_open(&config, &s) == RB_OK);
    CHECK(t->bytes == s->gc.allocated_bytes);
    s->flags |= RB_STRESS;
    CHECK(rb_scope_open(s, scope) == RB_OK);
    return s;
}
static void lookup_close(lookup_tracker *t, rb_handle_scope *scope) {
    rb_state *s = scope->state;
    CHECK(s->current->frame_count == 0 && s->current->cont_count == 0);
    CHECK(t->bytes == s->gc.allocated_bytes);
    CHECK(rb_scope_close(scope) == RB_OK);
    rb_close(s); CHECK(t->bytes == 0);
}
static rb_value lookup_value(rb_handle_scope *scope, rb_handle h) {
    rb_value value;
    CHECK(rb_handle_get(scope, h, &value) == RB_OK);
    return value;
}
static rb_handle lookup_eval(rb_handle_scope *scope, const char *text, const rb_handle *binding) {
    rb_handle result;
    rb_status status = rb_eval(scope, text, strlen(text), binding, &result);
    if (status != RB_OK) {
        char message[256]; size_t length = 0;
        fprintf(stderr, "lookup source: %s\n", text);
        if (rb_copy_string(scope, result, message, sizeof(message), &length) == RB_OK)
            fprintf(stderr, "lookup error: %.*s\n", (int)length, message);
    }
    CHECK(status == RB_OK);
    return result;
}
static void lookup_number(rb_handle_scope *scope, const char *text, const rb_handle *binding, int64_t expected) {
    rb_handle result = lookup_eval(scope, text, binding);
    int64_t n;
    CHECK(rb_get_integer(scope, result, &n) == RB_OK && n == expected);
}
static void lookup_error(rb_handle_scope *scope, const char *text, const rb_handle *binding, unsigned klass) {
    rb_handle result;
    rb_value error;
    CHECK(rb_eval(scope, text, strlen(text), binding, &result) == RB_EXCEPTION);
    error = lookup_value(scope, result);
    CHECK(rb_type(error, RB_T_EXCEPTION));
    CHECK(rb_header_of(error)->klass == (rb_class *)rb_header_of(scope->state->core[klass]));
    CHECK(scope->state->current->frame_count == 0);
}
static rb_value lookup_constant(rb_state *s, rb_class *scope, const char *name) {
    rb_value symbol = rb_intern(s, name, strlen(name));
    CHECK(symbol != RB_UNDEF);
    return rb_table_get(scope->constants, symbol);
}
static rb_class *lookup_class(rb_state *s, const char *name) {
    rb_value value = lookup_constant(s, (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]), name);
    CHECK(rb_type(value, RB_T_CLASS));
    return (rb_class *)rb_header_of(value);
}
static rb_method *lookup_method(rb_state *s, rb_class *klass, const char *name) {
    rb_value symbol = rb_intern(s, name, strlen(name));
    rb_method *method;
    CHECK(symbol != RB_UNDEF);
    method = rb_lookup(klass, symbol); CHECK(method);
    return method;
}
static void lookup_collect(rb_state *s, lookup_tracker *t) {
    size_t calls = t->calls;
    rb_collect(s); rb_collect(s);
    CHECK(t->calls == calls && t->bytes == s->gc.allocated_bytes);
}

static void protected_caller(void) {
    lookup_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = lookup_open(&t, &scope);
    rb_handle context, secret, keep, result;
    rb_method *invoke, *old_secret;
    rb_class *parent, *child;
    rb_value identity;
    uint64_t epoch;
    context = lookup_eval(&scope,
        "class Parent; def invoke(other); other.secret; end; end; "
        "class Child < Parent; protected; def secret(); 7; end; end; "
        "class Grandchild < Child; end; "
        "secret=Child.new; caller=Grandchild.new; binding", NULL);
    parent = lookup_class(s, "Parent"); child = lookup_class(s, "Child");
    invoke = lookup_method(s, parent, "invoke"); old_secret = lookup_method(s, child, "secret");
    CHECK(old_secret->owner == child && old_secret->visibility == 2);
    CHECK(rb_handle_push(&scope, rb_heap_value(old_secret), &keep) == RB_OK);
    secret = lookup_eval(&scope, "secret", &context); identity = lookup_value(&scope, secret);
    /* Every send of secret below executes the same Parent#invoke OP_SEND,
     * with the very same secret object. Only invoke's self changes. */
    lookup_number(&scope, "secret.invoke(secret)", &context, 7);
    lookup_number(&scope, "caller.invoke(secret)", &context, 7);
    lookup_error(&scope, "Parent.new.invoke(secret)", &context, RB_CORE_NO_METHOD_ERROR);
    lookup_collect(s, &t);
    lookup_number(&scope, "caller.invoke(secret)", &context, 7);
    lookup_error(&scope, "Parent.new.invoke(secret)", &context, RB_CORE_NO_METHOD_ERROR);
    CHECK(lookup_method(s, parent, "invoke") == invoke);
    result = lookup_eval(&scope, "secret", &context);
    CHECK(lookup_value(&scope, result) == identity);

    epoch = s->lookup_epoch;
    lookup_eval(&scope, "class Child; public(:secret); end", NULL);
    CHECK(s->lookup_epoch != epoch && old_secret->visibility == 2);
    lookup_number(&scope, "Parent.new.invoke(secret)", &context, 7);
    lookup_eval(&scope, "class Child; private('secret'); end", NULL);
    lookup_error(&scope, "secret.invoke(secret)", &context, RB_CORE_NO_METHOD_ERROR);
    lookup_eval(&scope, "class Child < Parent; protected(:secret); end", NULL);
    lookup_number(&scope, "caller.invoke(secret)", &context, 7);
    lookup_error(&scope, "Parent.new.invoke(secret)", &context, RB_CORE_NO_METHOD_ERROR);
    lookup_eval(&scope, "class Child; def secret(); 19; end; end", NULL);
    lookup_number(&scope, "Parent.new.invoke(secret)", &context, 19);
    CHECK(child->superclass == parent && old_secret->visibility == 2);
    CHECK(lookup_method(s, parent, "invoke") == invoke);
    lookup_collect(s, &t);
    CHECK(lookup_value(&scope, keep) == rb_heap_value(old_secret) && old_secret->code != NULL);
    lookup_number(&scope, "caller.invoke(secret)", &context, 19);
    lookup_close(&t, &scope);
}

static void visibility_declarations(void) {
    lookup_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = lookup_open(&t, &scope);
    rb_handle h;
    rb_value value;
    rb_class *klass;
    lookup_eval(&scope,
        "class Visible; public; def initialize(); 5; end; "
        "private; def hidden(); 31; end; "
        "public; def implicit(); hidden; end; def literal(); self.hidden; end; "
        "def copied(); other=self; other.hidden; end; private; end", NULL);
    klass = lookup_class(s, "Visible");
    CHECK(lookup_method(s, klass, "initialize")->visibility == 1);
    lookup_number(&scope, "Visible.new.implicit", NULL, 31);
    lookup_number(&scope, "Visible.new.literal", NULL, 31);
    lookup_error(&scope, "Visible.new.copied", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_error(&scope, "Visible.new.hidden", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_error(&scope, "Visible.new.initialize", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_eval(&scope, "class Visible; def reopened(); 41; end; end", NULL);
    lookup_number(&scope, "Visible.new.reopened", NULL, 41);
    h = lookup_eval(&scope, "class Visible; public; end", NULL);
    CHECK(lookup_value(&scope, h) == RB_NIL);
    h = lookup_eval(&scope, "class Visible; private; end", NULL);
    CHECK(lookup_value(&scope, h) == RB_NIL);
    h = lookup_eval(&scope, "class Visible; protected; end", NULL);
    CHECK(lookup_value(&scope, h) == RB_NIL);
    h = lookup_eval(&scope, "class Visible; public(:hidden); end", NULL);
    CHECK(lookup_value(&scope, h) == rb_intern(s, "hidden", 6));
    lookup_number(&scope, "Visible.new.hidden", NULL, 31);
    h = lookup_eval(&scope, "class Visible; private('hidden'); def after_named(); 43; end; end", NULL);
    CHECK(rb_is_symbol(lookup_value(&scope, h)));
    lookup_number(&scope, "Visible.new.after_named", NULL, 43);
    lookup_error(&scope, "Visible.new.hidden", NULL, RB_CORE_NO_METHOD_ERROR);
    h = lookup_eval(&scope, "class Visible; public(:hidden, 'initialize'); end", NULL);
    value = lookup_value(&scope, h); CHECK(rb_type(value, RB_T_ARRAY));
    CHECK(((rb_array *)rb_header_of(value))->length == 2);
    CHECK(rb_is_symbol(((rb_array *)rb_header_of(value))->items[0]));
    CHECK(rb_type(((rb_array *)rb_header_of(value))->items[1], RB_T_STRING));
    lookup_number(&scope, "Visible.new.initialize", NULL, 5);
    h = lookup_eval(&scope, "class Visible; self.private('hidden'); end", NULL);
    value = lookup_value(&scope, h); CHECK(rb_type(value, RB_T_STRING));
    CHECK(((rb_string *)rb_header_of(value))->length == 6);
    lookup_error(&scope, "Visible.private(:reopened)", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_error(&scope, "class Visible; copy=self; copy.public(:hidden); end", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_error(&scope, "class Visible; private(:absent); end", NULL, RB_CORE_NAME_ERROR);
    lookup_error(&scope, "class Visible; private(''); end", NULL, RB_CORE_NAME_ERROR);
    lookup_error(&scope, "class Visible; private('hidden\\0suffix'); end", NULL, RB_CORE_NAME_ERROR);
    lookup_error(&scope, "class Visible; private(1); end", NULL, RB_CORE_TYPE_ERROR);
    lookup_error(&scope, "class Visible; private(:reopened, :absent); end", NULL, RB_CORE_NAME_ERROR);
    lookup_error(&scope, "Visible.new.reopened", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_eval(&scope, "class Visible; public; def initialize(); 9; end; end", NULL);
    lookup_error(&scope, "Visible.new.initialize", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_number(&scope, "def top_hidden(); 17; end; top_hidden", NULL, 17);
    lookup_error(&scope, "Object.new.top_hidden", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_number(&scope,
        "class DefParent; private; def make(); def made(); 23; end; end; "
        "public(:make); end; class DefChild < DefParent; end; "
        "DefChild.new.make; DefParent.new.made", NULL, 23);
    CHECK(lookup_method(s, lookup_class(s, "DefParent"), "made")->owner == lookup_class(s, "DefParent"));

    /* All three selectors remain ordinary, replaceable Module methods. */
    lookup_eval(&scope,
        "class Module; def private(); 71; end; def protected(); 73; end; def public(); 79; end; end", NULL);
    lookup_number(&scope, "class DispatchPrivate; private; def value(); 11; end; end; DispatchPrivate.new.value", NULL, 11);
    lookup_number(&scope, "class DispatchProtected; protected; def value(); 13; end; end; DispatchProtected.new.value", NULL, 13);
    lookup_number(&scope, "class DispatchPublic; public; end", NULL, 79);
    lookup_collect(s, &t);
    lookup_close(&t, &scope);
}

static void inherited_visibility(void) {
    lookup_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = lookup_open(&t, &scope);
    rb_class *base, *left, *same;
    rb_method *original;
    rb_handle keep;
    lookup_eval(&scope,
        "class Base; def value(); 10; end; end; "
        "class Left < Base; private(:value); def read(); value; end; end; "
        "class Right < Base; end; class Same < Base; public(:value); end; "
        "class Bottom < Left; end", NULL);
    base = lookup_class(s, "Base"); left = lookup_class(s, "Left"); same = lookup_class(s, "Same");
    original = lookup_method(s, base, "value");
    CHECK(original->owner == base && original->visibility == 0);
    CHECK(rb_handle_push(&scope, rb_heap_value(original), &keep) == RB_OK);
    lookup_number(&scope, "Left.new.read", NULL, 10);
    lookup_number(&scope, "Bottom.new.read", NULL, 10);
    lookup_error(&scope, "Left.new.value", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_number(&scope, "Right.new.value", NULL, 10);
    CHECK(rb_table_get(same->methods, rb_intern(s, "value", 5)) == RB_UNDEF);
    lookup_eval(&scope, "class Base; def value(); 21; end; end", NULL);
    lookup_number(&scope, "Left.new.read", NULL, 21);
    lookup_number(&scope, "Right.new.value", NULL, 21);
    lookup_eval(&scope, "class Left; public(:value); end; class Base; private(:value); end", NULL);
    lookup_error(&scope, "Base.new.value", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_error(&scope, "Right.new.value", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_error(&scope, "Same.new.value", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_number(&scope, "Left.new.value", NULL, 21);
    lookup_number(&scope, "Bottom.new.value", NULL, 21);
    lookup_eval(&scope, "class Base; def value(); 27; end; end", NULL);
    lookup_number(&scope, "Left.new.value", NULL, 27);
    lookup_eval(&scope, "class Left; def value(); 31; end; end; class Base; def value(); 41; end; end", NULL);
    lookup_number(&scope, "Left.new.value", NULL, 31);
    lookup_number(&scope, "Base.new.value", NULL, 41);
    CHECK(lookup_method(s, left, "value")->owner == left);
    lookup_eval(&scope,
        "class GuardBase; def value(); 47; end; def invoke(other); other.value; end; end; "
        "class GuardChild < GuardBase; protected(:value); end; class GuardGrandchild < GuardChild; end", NULL);
    lookup_number(&scope, "GuardChild.new.invoke(GuardChild.new)", NULL, 47);
    lookup_number(&scope, "GuardGrandchild.new.invoke(GuardChild.new)", NULL, 47);
    lookup_error(&scope, "GuardBase.new.invoke(GuardChild.new)", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_eval(&scope, "class GuardBase; def value(); 53; end; end", NULL);
    lookup_number(&scope, "GuardGrandchild.new.invoke(GuardChild.new)", NULL, 53);
    lookup_error(&scope, "GuardBase.new.invoke(GuardChild.new)", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_collect(s, &t);
    CHECK(lookup_value(&scope, keep) == rb_heap_value(original) && original->visibility == 0);
    lookup_close(&t, &scope);
}

static const char lookup_deep[] =
    "proc { proc { proc { proc { proc { proc { proc { proc { 7 }.call }.call }.call }.call }.call }.call }.call }.call";
typedef struct lookup_callback {
    lookup_tracker *tracker;
    const char *superclass;
    unsigned calls;
} lookup_callback;
static rb_status lookup_superclass(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                                  const rb_handle *arguments, rb_handle *result, void *context) {
    lookup_callback *c = context;
    rb_status status;
    (void)receiver; (void)arguments; CHECK(argc == 0);
    ++c->calls;
    status = rb_eval(scope, lookup_deep, strlen(lookup_deep), NULL, result);
    if (status != RB_OK) return status;
    lookup_collect(scope->state, c->tracker);
    return rb_eval(scope, c->superclass, strlen(c->superclass), NULL, result);
}
static void classes_and_context(void) {
    lookup_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = lookup_open(&t, &scope);
    lookup_callback c = {&t, "SuperBase", 0};
    rb_class *base, *child, *outer;
    rb_handle context, result;
    rb_value token;
    CHECK(rb_define_native(s, "lookup_superclass", lookup_superclass, &c) == RB_OK);
    lookup_eval(&scope, "class SuperBase; end; class SuperChild < lookup_superclass(); end", NULL);
    base = lookup_class(s, "SuperBase"); child = lookup_class(s, "SuperChild");
    CHECK(c.calls == 1 && child->superclass == base);
    lookup_eval(&scope, "class SuperChild < lookup_superclass(); end; class SuperChild; end", NULL);
    CHECK(c.calls == 2 && child->superclass == base);
    c.superclass = "Object";
    lookup_error(&scope, "class SuperChild < lookup_superclass(); def changed(); 1; end; end", NULL, RB_CORE_TYPE_ERROR);
    CHECK(c.calls == 3 && child->superclass == base);
    CHECK(rb_table_get(child->methods, rb_intern(s, "changed", 7)) == RB_UNDEF);
    c.superclass = "1";
    lookup_error(&scope, "class SuperChild < lookup_superclass(); end", NULL, RB_CORE_TYPE_ERROR);
    CHECK(c.calls == 4 && child->superclass == base);
    lookup_error(&scope, "class BadSuper < nil; end", NULL, RB_CORE_TYPE_ERROR);
    lookup_error(&scope, "class BadSuper < :name; end", NULL, RB_CORE_TYPE_ERROR);
    lookup_error(&scope, "class BadSuper < 'Object'; end", NULL, RB_CORE_TYPE_ERROR);
    lookup_error(&scope, "class BadSuper < Object.new; end", NULL, RB_CORE_TYPE_ERROR);
    lookup_error(&scope, "class BadSuper < Enumerable; end", NULL, RB_CORE_TYPE_ERROR);
    lookup_error(&scope, "class BadSuper < Class; end", NULL, RB_CORE_TYPE_ERROR);
    lookup_error(&scope, "class Enumerable; end", NULL, RB_CORE_TYPE_ERROR);
    CHECK(lookup_constant(s, (rb_class *)rb_header_of(s->core[RB_CORE_OBJECT]), "BadSuper") == RB_UNDEF);
    context = lookup_eval(&scope, "n=0; provider=proc { n=n+1; SuperBase }; binding", NULL);
    lookup_number(&scope, "class RegisterSuper < provider.call; end; later=99; n", &context, 1);
    lookup_number(&scope, "class RegisterSuper < provider.call; end; n", &context, 2);
    lookup_number(&scope, "class RegisterSuper; end; n", &context, 2);
    lookup_error(&scope, "x=17; class ClassLocal; x; end", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_error(&scope, "x=17; class ClassLocal; def x_value(); x; end; end; ClassLocal.new.x_value", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_eval(&scope,
        "class Outer; class Token; def value(); 29; end; end; "
        "class Inner; def token(); Token; end; end; "
        "def inner(); Inner; end; def closure(); proc { Token.new.value }; end; end", NULL);
    outer = lookup_class(s, "Outer"); token = lookup_constant(s, outer, "Token");
    result = lookup_eval(&scope, "Outer.new.inner.new.token", NULL);
    CHECK(lookup_value(&scope, result) == token);
    lookup_number(&scope, "Outer.new.closure.call", NULL, 29);
    result = lookup_eval(&scope, "class Outer; binding.eval('Token'); end", NULL);
    CHECK(lookup_value(&scope, result) == token);
    context = lookup_eval(&scope, "class SavedContext; class Marker; end; private; binding; end", NULL);
    lookup_collect(s, &t);
    result = lookup_eval(&scope, "Marker", &context);
    CHECK(lookup_value(&scope, result) == lookup_constant(s, lookup_class(s, "SavedContext"), "Marker"));
    lookup_eval(&scope, "def hidden(); 61; end", &context);
    CHECK(lookup_method(s, lookup_class(s, "SavedContext"), "hidden")->visibility == 1);
    lookup_error(&scope, "SavedContext.new.hidden", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_eval(&scope, "public(:hidden)", &context);
    lookup_number(&scope, "SavedContext.new.hidden", NULL, 61);
    lookup_number(&scope,
        "class ConstBase; class Token; def value(); 37; end; end; "
        "def lexical(); Token.new.value; end; end; "
        "class ConstChild < ConstBase; class Token; def value(); 41; end; end; end; ConstChild.new.lexical", NULL, 37);
    lookup_number(&scope,
        "class ConstInherited < ConstBase; def inherited(); Token.new.value; end; end; ConstInherited.new.inherited", NULL, 37);
    lookup_number(&scope,
        "class Outer; class ConstLexical < ConstBase; def lexical(); Token.new.value; end; end; "
        "def lexical_child(); ConstLexical; end; end; Outer.new.lexical_child.new.lexical", NULL, 29);
    lookup_eval(&scope, "class Minimal < BasicObject; def value(); 47; end; end", NULL);
    lookup_number(&scope, "Minimal.new.value", NULL, 47);
    lookup_error(&scope, "class Minimal; Object; end", NULL, RB_CORE_NAME_ERROR);
    lookup_error(&scope, "class UnsupportedArray < Array; end; UnsupportedArray.new", NULL, RB_CORE_TYPE_ERROR);
    CHECK(s->stack_growths > 2 && s->collections > 0);
    lookup_collect(s, &t);
    lookup_close(&t, &scope);
}

static rb_status lookup_reentry(rb_handle_scope *scope, rb_handle receiver, uint32_t argc,
                               const rb_handle *arguments, rb_handle *result, void *context) {
    lookup_callback *c = context;
    rb_state *s = scope->state;
    uint32_t caller = s->current->frames[s->current->frame_count-1].previous;
    rb_method *old = s->current->frames[caller].method;
    rb_code *code = old->code;
    rb_class *owner = old->owner;
    rb_status status;
    const char *change = "class Live; private(:active); end";
    const char *replace = "class Live; def active(); 99; end; protected(:active); end";
    (void)receiver; (void)arguments; CHECK(argc == 0 && old->visibility == 0);
    ++c->calls;
    status = rb_eval(scope, change, strlen(change), NULL, result);
    if (status != RB_OK) return status;
    CHECK(old->visibility == 0 && lookup_method(s, owner, "active") != old);
    status = rb_eval(scope, replace, strlen(replace), NULL, result);
    if (status != RB_OK) return status;
    status = rb_eval(scope, lookup_deep, strlen(lookup_deep), NULL, result);
    if (status != RB_OK) return status;
    lookup_collect(s, c->tracker);
    CHECK(s->current->frames[caller].method == old);
    CHECK(old->code == code && old->owner == owner && old->visibility == 0);
    return RB_OK;
}
static void active_method_reentry(void) {
    lookup_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = lookup_open(&t, &scope);
    lookup_callback c = {&t, NULL, 0};
    CHECK(rb_define_native(s, "lookup_reentry", lookup_reentry, &c) == RB_OK);
    lookup_number(&scope,
        "class Live; def active(); lookup_reentry; 73; end; end; Live.new.active", NULL, 73);
    CHECK(c.calls == 1);
    lookup_error(&scope, "Live.new.active", NULL, RB_CORE_NO_METHOD_ERROR);
    lookup_number(&scope, "class Live; public(:active); end; Live.new.active", NULL, 99);
    lookup_collect(s, &t);
    lookup_close(&t, &scope);
}

static rb_code *lookup_compile(rb_handle_scope *scope, const char *text) {
    rb_state *s = scope->state;
    rb_handle source_root, code_root;
    rb_value source = rb_string_new(s, text, strlen(text));
    rb_code *code;
    CHECK(source != RB_UNDEF && rb_handle_push(scope, source, &source_root) == RB_OK);
    CHECK(rb_compile_text(s, source, NULL, &code) == RB_OK);
    CHECK(rb_handle_push(scope, rb_heap_value(code), &code_root) == RB_OK);
    return code;
}
static rb_status lookup_execute(rb_state *s, rb_code *code, rb_value *result) {
    rb_target home = {0, 0};
    rb_status status;
    rb_root_store(s, &s->pending_error, RB_NIL);
    status = rb_push_code(s, code, NULL, NULL, s->core[RB_CORE_TOP_SELF], home, 0, 0, RB_NO_INDEX);
    if (status == RB_OK) status = rb_run(s, 0, result);
    rb_request_clear(s);
    return status;
}
static void legacy_class_instruction(void) {
    lookup_tracker t = {0}; rb_handle_scope scope;
    rb_state *s = lookup_open(&t, &scope);
    rb_code *code = lookup_compile(&scope, "class Legacy; def value(); 67; end; end; Legacy.new.value");
    rb_value result = RB_NIL;
    uint32_t pc, rewritten = 0;
    for (pc = 0; pc < code->word_count; pc += 4) if (rb_code_word(code,pc) == OP_CLASS_EXT) {
        rb_class_site site;
        memcpy(&site, code->metadata+rb_code_word(code,pc+2), sizeof(site));
        CHECK(site.flags == RB_META_CLASS);
        test_set_word(code,pc,OP_CLASS); test_set_word(code,pc+2,site.name); test_set_word(code,pc+3,site.body);
        ++rewritten;
    }
    CHECK(rewritten == 1 && lookup_execute(s, code, &result) == RB_OK);
    CHECK(rb_is_fixnum(result) && rb_fixnum_get(result) == 67);
    s->lookup_epoch = UINT64_MAX;
    lookup_number(&scope, "class Legacy; def value(); 71; end; end; Legacy.new.value", NULL, 71);
    CHECK(s->lookup_epoch != 0);
    lookup_close(&t, &scope);
}
static void lookup_failures(void) {
    const char *text =
        "class FaultParent; def value(); 1; end; end; "
        "class FaultChild < FaultParent; private; def own(); 2; end; "
        "public; private(:value); def read(); value; end; "
        "private(:own, :read); public(:own, :read); end; "
        "class FaultParent; def value(); 13; end; end; FaultChild.new.read";
    size_t allocations, i;
    {
        lookup_tracker t = {0}; rb_handle_scope scope;
        rb_state *s = lookup_open(&t, &scope);
        rb_code *code = lookup_compile(&scope, text);
        rb_value result = RB_NIL;
        lookup_collect(s, &t);
        allocations = t.calls;
        CHECK(lookup_execute(s, code, &result) == RB_OK);
        allocations = t.calls-allocations;
        CHECK(rb_is_fixnum(result) && rb_fixnum_get(result) == 13);
        lookup_close(&t, &scope);
    }
    for (i = 1; i <= allocations; ++i) {
        lookup_tracker t = {0}; rb_handle_scope scope;
        rb_state *s = lookup_open(&t, &scope);
        rb_code *code = lookup_compile(&scope, text);
        rb_value result = RB_NIL;
        rb_status status;
        uint32_t roots = s->root_count;
        lookup_collect(s, &t);
        t.fail_at = t.calls+i;
        status = lookup_execute(s, code, &result);
        CHECK(status == RB_OOM);
        t.fail_at = 0;
        CHECK(s->current->frame_count == 0 && s->current->cont_count == 0 && s->current->value_count == 0);
        CHECK(s->root_count == roots && s->scope_token == scope.token);
        lookup_collect(s, &t);
        lookup_number(&scope,
            "class FaultParent; def value(); 17; end; end; "
            "class FaultChild < FaultParent; public; def read(); value; end; end; FaultChild.new.read", NULL, 17);
        lookup_close(&t, &scope);
    }
    printf("lookup runtime allocation-failure sweep: %zu points passed\n", allocations);
}

#include "guard_test.h"
#include "fast_test.h"
void rb_test_lookup(void) {
    fast_tests();
    guard_tests();
    protected_caller();
    visibility_declarations();
    inherited_visibility();
    classes_and_context();
    active_method_reentry();
    legacy_class_instruction();
    lookup_failures();
    puts("source inheritance, visibility, protected callers, and lookup reentry: passed");
}
