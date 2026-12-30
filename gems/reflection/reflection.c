/* Standard reflection. Method descriptors and ancestor occurrences are
 * immutable VM objects and are retained by a private, traced data reference. */
#include "rb_internal.h"
#include <ruby_gem.h>

static const rb_data_type bound_type = {NULL,NULL};
#define CALLBACK(fn) static rb_status fn(rb_handle_scope *sc, rb_handle self, uint32_t argc, \
    const rb_handle *args, rb_handle *out, void *ctx)

static rb_status symbol(rb_handle_scope *sc, rb_handle h, rb_value *v) {
    RB_TRY(rb_handle_get(sc,h,v));
    if (rb_type(*v,RB_T_STRING)) {
        rb_string *str=(rb_string *)rb_header_of(*v);
        *v=rb_intern(sc->state,(const char *)str->bytes,str->length);
        if (*v==RB_UNDEF) return RB_OOM;
    }
    if (!rb_is_symbol(*v)) return rb_gem_raise(sc,"TypeError","expected Symbol or String");
    return RB_OK;
}

CALLBACK(get_method) {
    rb_state *s=sc->state;
    rb_value recv,key;
    rb_handle klass,ref,fields[4];
    if (argc!=1) return rb_gem_arity_error(sc);
    RB_TRY(rb_handle_get(sc,self,&recv));
    RB_TRY(symbol(sc,args[0],&key));
    rb_class *k=rb_lookup_class(s,recv);
    RB_TRY(rb_class_prepare(s,k));
    rb_ancestor *at=k->lookup_head;
    rb_method *entry=rb_lookup_chain(&at,key);
    rb_method *m=rb_method_body(entry,&at);
    if (!m || (ctx && entry->visibility)) return rb_gem_raise(sc,"NameError","undefined method");
    fields[0]=self;
    RB_TRY(rb_handle_push(sc,rb_heap_value(m),&fields[1]));
    RB_TRY(rb_handle_push(sc,rb_heap_value(at),&fields[2]));
    RB_TRY(rb_handle_push(sc,key,&fields[3]));
    RB_TRY(rb_make_array(sc,4,fields,&ref));
    RB_TRY(rb_get_constant(sc,NULL,"Method",&klass));
    return rb_wrap_data(sc,klass,&bound_type,NULL,&ref,out);
}

CALLBACK(method_info) {
    rb_handle ref; void *payload;
    (void)args;
    if (argc) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_data(sc,self,&bound_type,&payload,&ref));
    if ((uintptr_t)ctx==1) {
        rb_value v;
        RB_TRY(rb_handle_get(sc,ref,&v));
        rb_method *m=(rb_method *)rb_header_of(((rb_array *)rb_header_of(v))->items[1]);
        return rb_handle_push(sc,rb_heap_value(m->owner),out);
    }
    return rb_array_get(sc,ref,(size_t)(uintptr_t)ctx,out);
}

CALLBACK(ivar) {
    rb_state *s=sc->state;
    rb_value obj,key,value;
    int mode=(int)(uintptr_t)ctx,writing=mode&1;
    if (argc!=(uint32_t)(writing+(mode<2))) return rb_gem_arity_error(sc);
    RB_TRY(rb_handle_get(sc,self,&obj));
    if (mode<2) { RB_TRY(symbol(sc,args[0],&key)); }
    else {
        rb_value sel=s->current->frames[s->current->frame_count-1].method->selector;
        rb_name *n=(rb_name *)s->symbols[rb_symbol_index(sel)].name;
        char field[258];
        if (!n->length || n->length>sizeof(field)-1) return RB_LIMIT;
        field[0]='@'; memcpy(field+1,n->bytes,n->length);
        key=rb_intern(s,field,n->length+1u-(unsigned)writing);
        if (key==RB_UNDEF) return RB_OOM;
    }
    if (!rb_ivar_name(s,key)) return rb_gem_raise(sc,"NameError","invalid instance variable name");
    if (!writing) {
        value=rb_ivar_get(obj,key);
        return rb_handle_push(sc,value==RB_UNDEF ? RB_NIL : value,out);
    }
    RB_TRY(rb_handle_get(sc,args[argc-1],&value));
    RB_TRY(rb_ivar_set(s,obj,key,value));
    *out=args[argc-1]; return RB_OK;
}

/* Seal the same two instructions as a Ruby reader. The constant owns the
 * field Symbol, even when the reader outlives its original name via alias. */
static rb_status define_reader(rb_handle_scope *sc, rb_handle owner, rb_value selector, rb_value field) {
    static const uint32_t words[] = {OP_IVAR_GET, 0, 0, 0, OP_FINISH, 0, 0, 0};
    rb_state *s=sc->state;
    rb_handle keep;
    rb_value klass;
    RB_TRY(rb_handle_get(sc,owner,&klass));
    if (!rb_type(klass,RB_T_CLASS) && !rb_type(klass,RB_T_MODULE))
        return rb_gem_raise(sc,"TypeError","expected class or module");
    if (rb_header_of(klass)->flags & RB_OBJ_FROZEN)
        return rb_gem_raise(sc,"FrozenError","frozen namespace");
    rb_code *code=(rb_code *)rb_object_new(s,RB_T_CODE,sizeof(*code),RB_CORE_COUNT);
    if (!code) return RB_OOM;
    RB_TRY(rb_handle_push(sc,rb_heap_value(code),&keep));
    code->constants=rb_mem(s,NULL,0,sizeof(rb_value));
    if (!code->constants) return RB_OOM;
    code->constants[0]=RB_NIL;
    code->constant_count=1;
    rb_gc_store(s,&code->h,code->constants,field);
    code->words=rb_mem(s,NULL,0,sizeof(words));
    if (!code->words) return RB_OOM;
    memcpy(code->words,words,sizeof(words));
    code->word_count=8;
    code->register_count=1;
    code->flags=C_METHOD;
    RB_TRY(rb_code_seal(s,code,RB_SEAL_SOURCE));
    return rb_define(s,(rb_class *)rb_header_of(klass),selector,code,0);
}

CALLBACK(attributes) {
    unsigned mode=(unsigned)(uintptr_t)ctx;
    RB_TRY(rb_make_array_cap(sc,argc,out));
    for (uint32_t i=0;i<argc;++i) {
        rb_value key;
        RB_TRY(symbol(sc,args[i],&key));
        rb_name *name=(rb_name *)sc->state->symbols[rb_symbol_index(key)].name;
        char buf[258];
        if (!name->length || name->length>255) return RB_LIMIT;
        buf[0]='@'; memcpy(buf+1,name->bytes,name->length);
        size_t n=name->length+1;
        rb_value field=rb_intern(sc->state,buf,n);
        if (field==RB_UNDEF) return RB_OOM;
        if (!rb_ivar_name(sc->state,field)) return rb_gem_raise(sc,"NameError","invalid attribute");
        rb_handle keep;
        RB_TRY(rb_handle_push(sc,field,&keep));
        for (unsigned j=0;j<2;++j) if (mode&(1u<<j)) {
            rb_handle sym;
            if (j) buf[n]='=';
            buf[n+j]=0;
            RB_TRY(rb_make_symbol(sc,buf+1,n+j-1,&sym));
            if (j) {
                RB_TRY(rb_define_method(sc,self,buf+1,ivar,(void *)3));
            } else {
                RB_TRY(define_reader(sc,self,key,field));
            }
            RB_TRY(rb_array_push(sc,*out,sym));
        }
    }
    return RB_OK;
}

CALLBACK(const_get) {
    rb_value key,owner;
    (void)ctx;
    if (argc!=1) return rb_gem_arity_error(sc);
    RB_TRY(symbol(sc,args[0],&key));
    RB_TRY(rb_handle_get(sc,self,&owner));
    for (rb_class *k=(rb_class *)rb_header_of(owner);k;k=k->superclass) {
        rb_value v=rb_table_get(k->constants,key);
        if (v!=RB_UNDEF && !rb_type(v,RB_T_AUTOLOAD)) return rb_handle_push(sc,v,out);
    }
    return rb_gem_raise(sc,"NameError","uninitialized constant");
}

static rb_status builtin(rb_handle_scope *sc,rb_handle owner,const char *name,unsigned id) {
    rb_value v,key;
    RB_TRY(rb_handle_get(sc,owner,&v));
    key=rb_intern(sc->state,name,strlen(name));
    if (key==RB_UNDEF) return RB_OOM;
    return rb_define(sc->state,(rb_class *)rb_header_of(v),key,NULL,id);
}

CALLBACK(struct_init) {
    rb_state *s=sc->state;
    rb_value receiver;
    (void)ctx;
    RB_TRY(rb_handle_get(sc,self,&receiver));
    rb_value names=rb_ivar_get(rb_heap_value(rb_header_of(receiver)->klass),rb_intern(s,"@members",8));
    if (!rb_type(names,RB_T_ARRAY)) return rb_gem_raise(sc,"TypeError","missing struct members");
    rb_array *members=(rb_array *)rb_header_of(names);
    if (argc>members->length) return rb_gem_arity_error(sc);
    for (uint32_t i=0;i<argc;++i) {
        rb_value value;
        RB_TRY(rb_handle_get(sc,args[i],&value));
        RB_TRY(rb_ivar_set(s,receiver,members->items[i],value));
    }
    *out=self;
    return RB_OK;
}

CALLBACK(struct_new) {
    rb_value super,ary;
    rb_handle members,tmp;
    rb_state *s=sc->state;
    (void)ctx;
    RB_TRY(rb_handle_get(sc,self,&super));
    if (!argc) return rb_gem_arity_error(sc);
    rb_class *k=(rb_class *)rb_object_new(s,RB_T_CLASS,sizeof(*k),RB_CORE_CLASS);
    if (!k) return RB_OOM;
    k->attached=k->name=RB_NIL;
    k->superclass=(rb_class *)rb_header_of(super);
    rb_gc_link(s,&k->h,&k->superclass->h);
    RB_TRY(rb_handle_push(sc,rb_heap_value(k),out));
    RB_TRY(rb_class_prepare(s,k));
    RB_TRY(rb_make_array_cap(sc,argc,&members));
    RB_TRY(rb_handle_get(sc,members,&ary));
    RB_TRY(attributes(sc,*out,argc,args,&tmp,(void *)3));
    for (uint32_t i=0;i<argc;++i) {
        rb_value key;
        RB_TRY(symbol(sc,args[i],&key));
        rb_name *n=(rb_name *)s->symbols[rb_symbol_index(key)].name;
        char buf[258];
        if (n->length>255) return RB_LIMIT;
        buf[0]='@'; memcpy(buf+1,n->bytes,n->length);
        rb_value field=rb_intern(s,buf,n->length+1);
        if (field==RB_UNDEF) return RB_OOM;
        RB_TRY(rb_array_append(s,(rb_array *)rb_header_of(ary),field));
    }
    rb_value id=rb_intern(s,"@members",8);
    if (id==RB_UNDEF) return RB_OOM;
    RB_TRY(rb_ivar_set(s,rb_heap_value(k),id,ary));
    RB_TRY(rb_define_private_method(sc,*out,"initialize",struct_init,NULL));
    rb_class *singleton;
    RB_TRY(rb_singleton_class(s,rb_heap_value(k),&singleton));
    return rb_define(s,singleton,rb_intern(s,"new",3),NULL,B_NEW);
}

CALLBACK(identity) {
    rb_value v;
    (void)ctx; (void)args;
    if (argc) return rb_gem_arity_error(sc);
    RB_TRY(rb_handle_get(sc,self,&v));
    rb_value id=rb_integer_literal(sc->state,(uint64_t)v,0);
    if (id==RB_UNDEF) return RB_OOM;
    return rb_handle_push(sc,id,out);
}

CALLBACK(monotonic) {
    int64_t id;
    (void)self; (void)ctx;
    if (argc!=1) return rb_gem_arity_error(sc);
    RB_TRY(rb_get_integer(sc,args[0],&id));
    if (id!=1) return rb_gem_raise(sc,"ArgumentError","unsupported clock");
    return rb_make_float(sc,(double)rb_monotonic_ns()/1e9,out);
}

/* Bounded byte-oriented matcher for linear patterns. Track all reachable
 * offsets per atom so repetitions never recurse or backtrack exponentially. */
static int atom_matches(int atom,unsigned char ch) {
    if (atom==256) return ch!='\n';
    if (atom==257) return ch>='0' && ch<='9';
    if (atom==258) return ch=='_' || (ch>='0' && ch<='9') ||
        (ch>='a' && ch<='z') || (ch>='A' && ch<='Z');
    if (atom==259) return ch==' ' || (ch>=9 && ch<=13);
    return atom==ch;
}

static int parse_count(const char *p,size_t len,size_t *pos,size_t *out) {
    size_t start=*pos,n=0;
    while (*pos<len && p[*pos]>='0' && p[*pos]<='9') {
        if (n>1000000) return 0;
        n=n*10+(unsigned)(p[(*pos)++]-'0');
    }
    *out=n; return *pos!=start;
}

static rb_status linear_match(rb_handle_scope *sc,const char *p,size_t len,
                              const char *text,size_t n,rb_handle *out) {
    size_t pos=0,depth=0,match=SIZE_MAX;
    int anchored=len>=2 && p[0]=='\\' && p[1]=='A';
    int end_anchor=len>=2 && p[len-2]=='\\' && p[len-1]=='z';
    if (anchored) pos=2;
    if (end_anchor) len-=2;
    if (n>UINT32_MAX/2 || len>16000000/(n+1)) return RB_LIMIT;
    size_t *a=rb_mem(sc->state,NULL,0,2*(n+1)*sizeof(*a));
    if (!a) return RB_OOM;
    size_t *b=a+n+1,*storage=a;
    for (size_t i=0;i<=n;++i) a[i]=anchored && i ? SIZE_MAX : i;
    while (pos<len) {
        int atom=(unsigned char)p[pos++];
        if (atom=='(') { ++depth; continue; }
        if (atom==')') { if (!depth) goto unsupported; --depth; continue; }
        if (atom=='\\') {
            if (pos==len) goto unsupported;
            atom=(unsigned char)p[pos++];
            if (atom=='w') atom=258;
            else if (atom=='d') atom=257;
            else if (atom=='s') atom=259;
            else if (atom=='n') atom='\n';
            else if (atom=='t') atom='\t';
            else if ((atom>='a' && atom<='z') || (atom>='A' && atom<='Z') ||
                     (atom>='0' && atom<='9')) goto unsupported;
        } else if (atom=='.') atom=256;
        else if (strchr("[]|^$*+?{}",atom)) goto unsupported;
        size_t min=1,max=1;
        if (pos<len && p[pos]=='{') {
            ++pos;
            if (!parse_count(p,len,&pos,&min)) goto unsupported;
            max=min;
            if (pos<len && p[pos]==',') {
                ++pos;
                if (pos<len && p[pos]=='}') max=SIZE_MAX;
                else if (!parse_count(p,len,&pos,&max)) goto unsupported;
            }
            if (max<min || pos>=len || p[pos++]!='}') goto unsupported;
        } else if (pos<len && strchr("*+?",p[pos])) {
            min=p[pos]=='+'; max=p[pos++]=='?' ? 1 : SIZE_MAX;
        }
        size_t streak=0,first=0;
        for (size_t i=0;i<=n;++i) {
            if (i && atom_matches(atom,(unsigned char)text[i-1])) ++streak;
            else streak=0;
            size_t width=streak<max ? streak : max;
            if (first<i-width) first=i-width;
            while (first<=i && a[first]==SIZE_MAX) ++first;
            b[i]=i>=min && first<=i-min ? a[first] : SIZE_MAX;
        }
        size_t *swap=a; a=b; b=swap;
    }
    if (depth) goto unsupported;
    for (size_t i=end_anchor ? n : 0;i<=n;++i) if (a[i]<match) match=a[i];
    rb_mem(sc->state,storage,2*(n+1)*sizeof(*a),0);
    return match==SIZE_MAX ? rb_make_nil(sc,out) : rb_make_integer(sc,(int64_t)match,out);
unsupported:
    rb_mem(sc->state,storage,2*(n+1)*sizeof(*a),0);
    return rb_gem_raise(sc,"ArgumentError","unsupported regular expression");
}

CALLBACK(match_string) {
    rb_handle pattern;
    const char *text,*source; size_t n,len;
    (void)ctx;
    if (argc!=1) return rb_gem_arity_error(sc);
    RB_TRY(rb_call(sc,args[0],"source",0,NULL,&pattern));
    RB_TRY(rb_string_view(sc,pattern,&source,&len));
    RB_TRY(rb_string_view(sc,self,&text,&n));
    return linear_match(sc,source,len,text,n,out);
}

rb_status rb_gem_reflection_init(rb_handle_scope *sc) {
    rb_handle obj,mod,method,record,process,clock_id,str;
    RB_TRY(rb_get_constant(sc,NULL,"String",&str));
    RB_TRY(rb_define_method(sc,str,"=~",match_string,NULL));
    RB_TRY(rb_define_module(sc,NULL,"Process",&process));
    RB_TRY(rb_make_integer(sc,1,&clock_id));
    RB_TRY(rb_define_constant(sc,&process,"CLOCK_MONOTONIC",clock_id));
    RB_TRY(rb_define_singleton_method(sc,process,"clock_gettime",monotonic,NULL));
    RB_TRY(rb_define_class(sc,NULL,"Struct",NULL,&record));
    RB_TRY(rb_define_singleton_method(sc,record,"new",struct_new,NULL));
    RB_TRY(rb_get_constant(sc,NULL,"Object",&obj));
    RB_TRY(rb_get_constant(sc,NULL,"Module",&mod));
    RB_TRY(rb_define_class(sc,NULL,"Method",NULL,&method));
    RB_TRY(rb_define_method(sc,obj,"object_id",identity,NULL));
    RB_TRY(rb_define_method(sc,obj,"method",get_method,NULL));
    RB_TRY(rb_define_method(sc,obj,"public_method",get_method,(void *)1));
    RB_TRY(rb_define_method(sc,method,"receiver",method_info,NULL));
    RB_TRY(rb_define_method(sc,method,"name",method_info,(void *)3));
    RB_TRY(rb_define_method(sc,method,"owner",method_info,(void *)1));
    RB_TRY(builtin(sc,method,"call",B_BOUND_CALL));
    RB_TRY(builtin(sc,method,"[]",B_BOUND_CALL));
    RB_TRY(builtin(sc,method,"===",B_BOUND_CALL));
    RB_TRY(builtin(sc,obj,"!",B_LOGICAL_NOT));
    RB_TRY(builtin(sc,mod,"module_function",B_MODULE_FUNCTION));
    RB_TRY(rb_define_method(sc,obj,"instance_variable_get",ivar,NULL));
    RB_TRY(rb_define_method(sc,obj,"instance_variable_set",ivar,(void *)1));
    RB_TRY(rb_define_method(sc,mod,"const_get",const_get,NULL));
    RB_TRY(rb_define_method(sc,mod,"attr_reader",attributes,(void *)1));
    RB_TRY(rb_define_method(sc,mod,"attr_writer",attributes,(void *)2));
    return rb_define_method(sc,mod,"attr_accessor",attributes,(void *)3);
}
