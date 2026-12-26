/* Snapshot the active Fiber before the first handler/pop. Build privately;
 * neither allocation denial nor reraising can publish a partial backtrace. */
#include <stdio.h>
#include <inttypes.h>
#include "rb_location.h"
static rb_value trace_line(rb_state *s,const rb_frame *r,const rb_frame *location) {
    const char *path,*owner=NULL,*label="<main>"; size_t pn,on=0,ln=6;
    rb_code *code=location->code; uint32_t pc=location->pc>=4 ? location->pc-4 : 0;
    int64_t line=rb_code_location(code,pc,&path,&pn); char number[48]; int n; rb_string *str; unsigned char *p; size_t bytes;
    rb_method *method=r->method;
    if (!method && r->code && !(r->code->flags & (C_PROC|C_CLASS))) {
        rb_env *e=r->env; while (e && !e->method) e=e->outer; if (e) method=e->method;
    }
    if (method && rb_is_symbol(method->selector)) {
        rb_name *name=(rb_name *)s->symbols[rb_symbol_index(method->selector)].name;
        label=(const char *)name->bytes; ln=name->length;
        if (method->owner && rb_type(method->owner->name,RB_T_STRING)) {
            rb_string *k=(rb_string *)rb_header_of(method->owner->name);owner=(const char *)k->bytes;on=k->length;
        }
    } else if (r->code && (r->code->flags & C_PROC)) {label="block";ln=5;}
    n=snprintf(number,sizeof(number),":%" PRId64 ":in '",line); if (n<0 || (size_t)n>=sizeof(number)) return RB_UNDEF;
    bytes=pn+(size_t)n+on+(owner!=NULL)+ln+1; if (bytes>UINT32_MAX) return RB_UNDEF;
    str=rb_string_alloc(s,(uint32_t)bytes); if (!str) return RB_UNDEF;
    p=str->bytes; str->length=(uint32_t)bytes;
    if (pn) {memcpy(p,path,pn);p+=pn;} memcpy(p,number,(size_t)n);p+=n;
    if (owner) {memcpy(p,owner,on);p+=on;*p++='#';} memcpy(p,label,ln);p[ln]='\'';
    return rb_heap_value(str);
}
static int capture_trace(rb_state *s,rb_exception *e) {
    rb_fiber *f=s->current; uint32_t i; rb_array *a=(rb_array *)rb_object_new(s,RB_T_ARRAY,sizeof(*a),RB_CORE_ARRAY);
    if (!a) return 0;
    a->items=rb_mem(s,NULL,0,(size_t)f->frame_count*sizeof(rb_value)); if (!a->items) return 0;
    a->capacity=f->frame_count;
    for (i=f->frame_count;i;--i) {
        rb_frame *r=&f->frames[i-1],*loc=r; rb_value v;
        if (!r->code) {
            if (!r->method || (r->method->builtin_id!=B_EVAL && r->method->builtin_id<B_NATIVE)) continue;
            while (!loc->code && loc!=f->frames) --loc;
        }
        v=trace_line(s,r,loc); if (v==RB_UNDEF) return 0; rb_gc_store(s,&a->h,a->items+a->length++,v);
    }
    rb_gc_store(s,&e->h,&e->backtrace,rb_heap_value(a)); return 1;
}
