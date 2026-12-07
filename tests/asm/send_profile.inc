/* Single-state probe. Observe a compact SEND immediately following a short
 * Assembly run. Keep scalar identity, never a movable frame, weak method or
 * Ruby name pointer across the guard and the potentially relocating setup. */
#include "../../src/rb_send_probe.h"
enum { SR_LOOKUP_IMMEDIATE, SR_RUBY, SR_BUILTIN, SR_MISSING, SR_ERROR, SR_COUNT };
static const struct {unsigned id; const char *name;} primitives[]={
    {B_ADD,"add"},{B_SUB,"sub"},{B_INTEGER_MUL,"mul"},{B_INTEGER_DIVIDE,"div"},{B_MOD,"mod"},{B_MODULO,"modulo"},
    {B_INTEGER_EQUAL,"eq"},{B_LESS,"lt"},{B_LESS_EQUAL,"le"},{B_GREATER,"gt"},{B_GREATER_EQUAL,"ge"}
};
#define NPRIM (sizeof(primitives)/sizeof(*primitives))
typedef struct send_row {
    rb_value last_symbol; unsigned name,length;
    uint64_t guard[SG_COUNT],route[SR_COUNT],body[NPRIM];
} send_row;
/* Fixed observer storage keeps both the VM and host allocators out of the
 * measurement. Exceeding the inventory capacity fails rather than truncating. */
static struct {
    send_row rows[256]; unsigned char names[65536]; unsigned used,bytes;
    int enabled; uint64_t invocation; uint32_t pc; send_row *pending;
} sends;

static void send_begin(void) {
    CHECK(!sends.enabled && !sends.invocation); memset(&sends,0,sizeof(sends)); sends.enabled=1;
}
static void send_stop(const rb_frame *r) {
    if (!sends.enabled) return;
    CHECK(!sends.invocation && r->invocation); sends.invocation=r->invocation; sends.pc=r->pc;
}
static send_row *send_selector(const rb_state *s,rb_value selector) {
    static const unsigned char invalid[]="<invalid-site>",internal[]="<non-symbol>";
    const unsigned char *bytes=invalid; unsigned n=sizeof(invalid)-1,i;
    send_row *row;
    if (selector!=RB_UNDEF && !rb_is_symbol(selector)) selector=RB_NIL;
    for (i=0;i<sends.used;++i) if (sends.rows[i].last_symbol==selector) return &sends.rows[i];
    if (selector==RB_NIL) {bytes=internal; n=sizeof(internal)-1;}
    else if (selector!=RB_UNDEF) {
        uint32_t index=rb_symbol_index(selector); const rb_symbol_entry *e; const rb_name *name;
        CHECK(rb_is_symbol(selector) && index<s->symbol_count); e=&s->symbols[index];
        CHECK(e->name && e->generation==rb_symbol_generation(selector));
        name=(const rb_name *)e->name; bytes=name->bytes; n=name->length;
    }
    for (i=0;i<sends.used;++i) {
        row=&sends.rows[i];
        if (rb_is_symbol(row->last_symbol) && rb_is_symbol(selector) && row->length==n && !memcmp(sends.names+row->name,bytes,n)) {
            row->last_symbol=selector; return row;
        }
    }
    CHECK(sends.used<sizeof(sends.rows)/sizeof(*row) && n<=sizeof(sends.names)-sends.bytes);
    row=&sends.rows[sends.used++]; row->last_symbol=selector; row->name=sends.bytes; row->length=n;
    memcpy(sends.names+sends.bytes,bytes,n); sends.bytes+=n; return row;
}
void rb_observe_send_guard(rb_state *s,const rb_frame *r,rb_value selector,enum rb_send_guard guard,unsigned builtin) {
    send_row *row; unsigned i;
    if (!sends.invocation) return;
    CHECK(!sends.pending && r->invocation==sends.invocation && r->pc==sends.pc+4 && guard<SG_COUNT);
    row=send_selector(s,selector); ++row->guard[guard];
    if (guard==SG_INLINE) {
        for (i=0;i<NPRIM && primitives[i].id!=builtin;++i) {}
        CHECK(i<NPRIM); ++row->body[i]; sends.invocation=0;
    } else if (guard==SG_INVALID) { ++row->route[SR_ERROR]; sends.invocation=0; }
    else sends.pending=row;
}
void rb_observe_send_setup(rb_state *s,uint32_t callers,rb_status status) {
    rb_fiber *f=s->current; unsigned route;
    if (!sends.invocation) return;
    CHECK(sends.pending && callers && callers<=f->frame_count && f->frames[callers-1].invocation==sends.invocation &&
          f->frames[callers-1].pc==sends.pc+4);
    if (status!=RB_OK) route=SR_ERROR;
    else if (f->frame_count==callers) route=SR_LOOKUP_IMMEDIATE;
    else {
        const rb_frame *callee=&f->frames[callers]; CHECK(f->frame_count==callers+1 && callee->method);
        route=callee->method->code ? SR_RUBY : callee->method->builtin_id==B_MISSING_DRIVER ? SR_MISSING : SR_BUILTIN;
    }
    ++sends.pending->route[route]; sends.invocation=0; sends.pending=NULL;
}
static void send_finish(uint64_t expected,int report) {
    static const char *const guard_names[]={"inline","key","stale","target","operands","packet","sweep","serial","result_miss","disabled","invalid"};
    static const char *const route_names[]={"lookup_immediate","ruby_frame","builtin_frame","missing_frame","setup_error"};
    uint64_t total=0,hot=0,routes[SR_COUNT]={0}; unsigned i,j;
    _Static_assert(sizeof(guard_names)/sizeof(*guard_names)==SG_COUNT && sizeof(route_names)/sizeof(*route_names)==SR_COUNT,"send probe columns");
    CHECK(sends.enabled && !sends.invocation && !sends.pending);
    for (i=0;i<sends.used;++i) {
        send_row *r=&sends.rows[i]; uint64_t n=0,setup=0,bodies=0;
        for (j=0;j<SG_COUNT;++j) n+=r->guard[j];
        for (j=0;j<SR_COUNT;++j) {setup+=r->route[j]; routes[j]+=r->route[j];}
        for (j=0;j<NPRIM;++j) bodies+=r->body[j];
        CHECK(bodies==r->guard[SG_INLINE] && n==setup+bodies); total+=n; hot+=bodies;
        if (!report) continue;
        fputs("send selector=\"",stdout);
        for (j=0;j<r->length;++j) {
            unsigned ch=sends.names[r->name+j];
            if (ch<32 || ch>126 || ch=='"' || ch=='\\') printf("\\x%02X",ch); else putchar((int)ch);
        }
        printf("\" handoffs=%" PRIu64,n);
        for (j=0;j<SG_COUNT;++j) if (r->guard[j]) printf(" %s=%" PRIu64,guard_names[j],r->guard[j]);
        for (j=0;j<SR_COUNT;++j) if (r->route[j]) printf(" %s=%" PRIu64,route_names[j],r->route[j]);
        for (j=0;j<NPRIM;++j) if (r->body[j]) printf(" inline_%s=%" PRIu64,primitives[j].name,r->body[j]);
        putchar('\n');
    }
    CHECK(total==expected); sends.enabled=0;
    if (report) {
        printf("send_total handoffs=%" PRIu64 " inline=%" PRIu64,total,hot);
        for (j=0;j<SR_COUNT;++j) printf(" %s=%" PRIu64,route_names[j],routes[j]);
        putchar('\n');
    }
}
