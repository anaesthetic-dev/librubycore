#include "../src/rb_internal.h"
#include <stdio.h>

/* Ruby 3.4.1 Hash.html, Object.html, Integer.html, String.html, Array.html.
 * Composite mutation/suspension/OOM cases are independent project fixtures. */
#define HT(c) do { if (!(c)) { fprintf(stderr,"%s:%d: Hash: %s\n",__FILE__,__LINE__,#c); exit(1); } } while (0)
#include "../tools/test_align.h"
typedef union ht_allocation { rb_test_alignment align; size_t bytes; } ht_allocation;
typedef struct ht_tracker { size_t bytes,calls,deny,moves; int no_alloc; } ht_tracker;
static void *ht_alloc(void *context, void *old, size_t before, size_t after) {
    ht_tracker *t=context; ht_allocation *a=old ? (ht_allocation *)old-1 : NULL,*b;
    HT(a ? a->bytes==before : !before);
    if (!after) { if (a) { t->bytes-=before; memset(old,0xa5,before); free(a); } return NULL; }
    HT(!t->no_alloc); ++t->calls; if (t->deny && t->calls>=t->deny) return NULL;
    b=malloc(sizeof(*b)+after); HT(b); b->bytes=after; memset(b+1,0xcd,after);
    if (a) { memcpy(b+1,old,before<after ? before : after); memset(old,0xa5,before); free(a); ++t->moves; }
    t->bytes=t->bytes-before+after; return b+1;
}
static rb_state *ht_open(ht_tracker *t, rb_handle_scope *scope) {
    rb_state *s; rb_config config={ht_alloc,t,32u*1024u*1024u};
    HT(rb_open(&config,&s)==RB_OK); s->flags|=RB_STRESS; HT(rb_scope_open(s,scope)==RB_OK); return s;
}
static void ht_collect(rb_state *s, ht_tracker *t) { t->no_alloc=1; rb_collect(s); rb_collect(s); t->no_alloc=0; }
static void ht_idle(rb_state *s) {
    HT(!s->current->frame_count && !s->current->value_count && !s->current->cont_count);
    HT(!s->current->open_upvalues && s->current->transfer.kind==RB_X_NONE && s->current->handled_exception==RB_NIL);
}
static void ht_close(ht_tracker *t, rb_handle_scope *scope) {
    rb_state *s=scope->state; ht_idle(s); HT(s->gc.allocated_bytes==t->bytes);
    HT(rb_scope_close(scope)==RB_OK); rb_close(s); HT(!t->bytes);
}
static rb_value ht_value(rb_handle_scope *scope, rb_handle h) {
    rb_value v; HT(rb_handle_get(scope,h,&v)==RB_OK); return v;
}
static rb_handle ht_root(rb_handle_scope *scope, rb_value value) {
    rb_handle out; HT(rb_handle_push(scope,value,&out)==RB_OK); return out;
}
static rb_handle ht_eval(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    rb_handle out; rb_status status=rb_eval(scope,source,strlen(source),binding,&out);
    if (status!=RB_OK) {
        char message[256]; size_t length; fprintf(stderr,"Hash status %u: %s\n",(unsigned)status,source);
        if (rb_copy_string(scope,out,message,sizeof(message),&length)==RB_OK) fprintf(stderr,"%.*s\n",(int)length,message);
    }
    HT(status==RB_OK); return out;
}
static void ht_true(rb_handle_scope *scope, const char *source) {
    if (ht_value(scope,ht_eval(scope,source,NULL))!=RB_TRUE) { fprintf(stderr,"Hash false: %s\n",source); HT(0); }
}
static void ht_number(rb_handle_scope *scope, const char *source, const rb_handle *binding, int64_t expected) {
    rb_handle out=ht_eval(scope,source,binding); int64_t n; HT(rb_get_integer(scope,out,&n)==RB_OK && n==expected);
}
static rb_handle ht_call(rb_handle_scope *scope, rb_handle self, const char *name, unsigned argc, const rb_handle *args) {
    rb_handle out; HT(rb_call(scope,self,name,argc,args,&out)==RB_OK); return out;
}
static void ht_semantics(void) {
    ht_tracker t={0}; rb_handle_scope scope; rb_state *s=ht_open(&t,&scope); size_t i;
    static const char *const cases[]={
        "h=Hash.new; h[:a]=nil; h[:b]=false; h[:a]=42; [h.size,h[:a],h[:b],h[:x],h.key?(:a),h.key?(:x)]==[2,42,false,nil,true,false]",
        "h={:a=>1,:b=>2,:c=>3}; h.delete(:b); h[:b]=4; h.keys==[:a,:c,:b] && h.values==[1,3,4]",
        "h=Hash.new(7); h[:missing]==7 && h.default==7 && h.default(:key)==7 && h.default_proc==nil",
        "h=Hash.new {|hash,key| hash[key]=42}; h.default==nil && h[:a]==42 && h.size==1 && h[:a]==42",
        "h={:a=>1}; x=h.delete(:a) {|key| 99}; y=h.delete(:b) {|key| key}; [x,y,h.size]==[1,:b,0]",
        "h=Hash.new(9); h[:a]=1; h.clear==h && h.empty? && h.default==9",
        "class HTChild < Hash; end; h=HTChild.new(7); h[:a]=42; h[:a]==42 && h[:b]==7",
        "class HTInit < Hash; def initialize(x); self[:init]=x; 99; end; end; HTInit.new(42)[:init]==42",
        "class HTCollision; def hash(); 7; end; def eql?(other); false; end; end; "
          "a=HTCollision.new; b=HTCollision.new; h={a=>1,b=>2}; h[a]==1 && h[b]==2 && h.size==2",
        "class HTEqual; def hash(); 8; end; def eql?(other); true; end; end; "
          "a=HTEqual.new; b=HTEqual.new; h={a=>1}; h[b]=42; h.size==1 && h.keys[0]==a && h[a]==42",
        "class HTStored; def hash(); 9; end; def eql?(other); raise('wrong receiver'); end; end; "
          "class HTQuery; def hash(); 9; end; def eql?(other); true; end; end; h={HTStored.new=>42}; h[HTQuery.new]==42",
        "class HTHashCode; def to_int(); 15; end; end; class HTConverted; def hash(); HTHashCode.new; end; end; "
          "a=HTConverted.new; h={a=>42}; h[a]==42",
        "class HTBigCode; def hash(); -18446744073709551615; end; def eql?(other); 0; end; end; "
          "h={HTBigCode.new=>42}; h[HTBigCode.new]==42",
        "class HTReplace; def hash(); 7; end; def eql?(other); true; end; end; "
          "a=HTReplace.new; b=HTReplace.new; h={a=>42}; p=proc {h[b]}; first=p.call; "
          "class HTReplace; def eql?(other); false; end; end; first==42 && p.call==nil",
        "class HTCallbackOrder; def initialize(trace); @trace=trace; end; "
          "def hash(); @trace<<:hash; 17; end; def eql?(other); @trace<<:eql; true; end; end; "
          "a=HTCallbackOrder.new([]); h={a=>42}; trace=[]; b=HTCallbackOrder.new(trace); "
          "first=h[b]==42 && trace==[:hash,:eql]; "
          "class HTCallbackOrder; def hash(); @trace<<:replacement; 19; end; end; "
          "trace=[]; b=HTCallbackOrder.new(trace); first && h[b]==nil && trace==[:replacement]",
        "begin; class HTBad; def hash(); 'bad'; end; end; h={HTBad.new=>1}; false; rescue TypeError; true; end",
        "begin; class HTBadInt; def to_int(); 'bad'; end; end; class HTBad2; def hash(); HTBadInt.new; end; end; "
          "h={HTBad2.new=>1}; false; rescue TypeError; true; end",
        "begin; class HTRaise; def hash(); raise('hash'); end; end; h={HTRaise.new=>1}; false; rescue=>e; e.message=='hash'; end",
        "begin; Hash.new(1) {|h,k| 2}; false; rescue ArgumentError; true; end",
        "h={'a'=>1}; h.keys[0].frozen?",
        "[1,[2,'x']].eql?([1,[2,'x']]) && [1,[2,'x']].hash==[1,[2,'x']].hash",
        "h={[1,[2,'x']]=>42}; h[[1,[2,'x']]]==42",
        "a=[]; a<<a; b=[]; b<<b; c=[b]; h={a=>42}; a.eql?(c) && a.hash==c.hash && h[c]==42",
        "a=18446744073709551615; b=a+a; h={b=>42}; h[a+a]==42 && b.eql?(a+a) && b.hash==(a+a).hash"
    };
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) { ht_true(&scope,cases[i]); ht_idle(s); ht_collect(s,&t); }
    ht_true(&scope,"class Proc; def call(h,k); raise('do not dispatch'); end; end; h=Hash.new {|a,k| 42}; h[:a]==42");
    ht_true(&scope,"class Hash; def default(k); 41; end; end; {}[:missing]==41");
    HT(t.moves>0); ht_close(&t,&scope);
}
static rb_handle ht_float(rb_handle_scope *scope, uint64_t bits) {
    rb_value v;
    if (!rb_try_flonum_bits(bits,&v)) {
        rb_float *f=(rb_float *)rb_object_new(scope->state,RB_T_FLOAT,sizeof(*f),RB_CORE_FLOAT);
        HT(f); f->bits=bits; v=rb_heap_value(f);
    }
    return ht_root(scope,v);
}
static void ht_growth(void) {
    ht_tracker t={0}; rb_handle_scope scope; rb_state *s=ht_open(&t,&scope);
    rb_handle owner=ht_eval(&scope,"{}",NULL), keys[5], copy;
    rb_hash *h=(rb_hash *)rb_header_of(ht_value(&scope,owner));
    rb_table *table; size_t calls,bytes; unsigned i,j;
    for (i=0;i<5;++i) keys[i]=ht_root(&scope,rb_intern(s,&"abcde"[i],1));
    calls=t.calls; bytes=t.bytes;
    for (i=0;i<2;++i)
        HT(rb_hash_symbol_set(s,h,ht_value(&scope,keys[i]),rb_fixnum(i))==RB_OK);
    HT(t.calls==calls && t.bytes==bytes && !h->table && h->small_len==2);
    HT(rb_hash_promote(s,h)==RB_OK);
    table=h->table;
    HT(t.calls==calls+1 && t.bytes==bytes+sizeof(*table)+rb_hash_buffer_bytes(2));
    HT(table->capacity==2 && table->entries==(rb_entry *)(table+1));
    /* Deny both the first spill and a moving resize. Each failure must
     * leave the old capacity, rings, serial and ordered keys intact. */
    for (;i<5;++i) {
        if (i==2 || i==4) {
            rb_entry *entries=table->entries; uint32_t *buckets=table->buckets;
            uint64_t serial=table->mutation;
            copy=ht_root(&scope,rb_hash_copy(s,ht_value(&scope,owner)));
            t.deny=t.calls+1;
            HT(rb_hash_symbol_set(s,h,ht_value(&scope,keys[i]),rb_fixnum(i))==RB_OOM);
            HT(t.calls==t.deny && s->pending_error==s->core[RB_CORE_OOM]);
            rb_root_store(s,&s->pending_error,RB_NIL); ht_collect(s,&t); t.deny=0;
            HT(h->table==table && table->entries==entries && table->buckets==buckets);
            HT(table->mutation==serial && table->capacity==i && table->used==i);
            for (j=0;j<i;++j) {
                HT(ht_value(&scope,ht_call(&scope,owner,"[]",1,&keys[j]))==rb_fixnum(j));
                HT(ht_value(&scope,ht_call(&scope,copy,"[]",1,&keys[j]))==rb_fixnum(j));
            }
        }
        calls=t.calls;
        HT(rb_hash_symbol_set(s,h,ht_value(&scope,keys[i]),rb_fixnum(i))==RB_OK);
        HT(t.calls-calls==(i==2 || i==4) && h->table==table && table->used==i+1);
    }
    ht_collect(s,&t);
    for (i=0;i<5;++i) {
        HT(table->entries[i].key==ht_value(&scope,keys[i]));
        HT(ht_value(&scope,ht_call(&scope,owner,"[]",1,&keys[i]))==rb_fixnum(i));
    }
    ht_close(&t,&scope);
}
static void ht_storage(void) {
    ht_tracker t={0}; rb_handle_scope scope; rb_state *s=ht_open(&t,&scope);
    rb_handle h=ht_eval(&scope,"{}",NULL), args[2], key, out, keys; rb_hash *hash; rb_string *str; unsigned i;
    key=ht_root(&scope,rb_string_new(s,"abc",3)); args[0]=key; args[1]=ht_root(&scope,rb_fixnum(42));
    (void)ht_call(&scope,h,"[]=",2,args); str=(rb_string *)rb_header_of(ht_value(&scope,key)); str->bytes[0]='z';
    args[0]=ht_root(&scope,rb_string_new(s,"abc",3)); out=ht_call(&scope,h,"[]",1,args); HT(ht_value(&scope,out)==rb_fixnum(42));
    keys=ht_call(&scope,h,"keys",0,NULL);
    { rb_value saved=((rb_array *)rb_header_of(ht_value(&scope,keys)))->items[0];
      HT(saved!=ht_value(&scope,key) && (rb_header_of(saved)->flags & RB_OBJ_FROZEN)); }
    h=ht_eval(&scope,"{}",NULL); args[0]=ht_float(&scope,0); (void)ht_call(&scope,h,"[]=",2,args);
    args[0]=ht_float(&scope,RB_SIGN); HT(ht_value(&scope,ht_call(&scope,h,"[]",1,args))==rb_fixnum(42));
    args[0]=ht_root(&scope,rb_fixnum(0)); (void)ht_call(&scope,h,"[]=",2,args);
    HT(ht_value(&scope,ht_call(&scope,h,"size",0,NULL))==rb_fixnum(2));
    for (i=1;i<=300;++i) { args[0]=ht_root(&scope,rb_fixnum(i)); (void)ht_call(&scope,h,"[]=",2,args); }
    ht_collect(s,&t); keys=ht_call(&scope,h,"keys",0,NULL);
    HT(((rb_array *)rb_header_of(ht_value(&scope,keys)))->length==302);
    hash=(rb_hash *)rb_header_of(ht_value(&scope,h)); hash->table->mutation=UINT64_MAX;
    HT(rb_call(&scope,h,"[]=",2,args,&out)==RB_EXCEPTION);
    HT(rb_header_of(ht_value(&scope,out))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_RANGE_ERROR]));
    hash->table->mutation=0; ht_idle(s); ht_collect(s,&t); ht_close(&t,&scope);
}
typedef struct ht_native { rb_handle binding; int action,calls; } ht_native;
static rb_status ht_reenter(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                            const rb_handle *args, rb_handle *out, void *context) {
    ht_native *n=context; rb_state *s=scope->state; rb_fiber *f=s->current; rb_status status;
    (void)self; (void)argc; (void)args; ++n->calls;
    status=rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1);
    if (status!=RB_OK) return status;
    rb_collect(s);
    if (n->action) {
        const char *source=n->action==1 ? "h.clear" : "h[:a]=1; h[:b]=2; h[:c]=3; h[:d]=4; h[:e]=5";
        n->action=0; status=rb_eval(scope,source,strlen(source),&n->binding,out);
        if (status!=RB_OK) return status;
    }
    return rb_handle_push(scope,RB_TRUE,out);
}
static void ht_callbacks(void) {
    ht_tracker t={0}; rb_handle_scope scope; rb_state *s=ht_open(&t,&scope); ht_native native={0}; rb_handle b;
    HT(rb_define_native(s,"ht_reenter",ht_reenter,&native)==RB_OK);
    b=ht_eval(&scope,"class HTNative; def hash(); 7; end; def eql?(other); ht_reenter; end; end; "
        "key=HTNative.new; probe=HTNative.new; h={key=>42}; binding",NULL); native.binding=b;
    native.action=2; ht_number(&scope,"h[probe]",&b,42); HT(native.calls>=2);
    native.action=1; HT(ht_value(&scope,ht_eval(&scope,"h[probe]",&b))==RB_NIL);
    b=ht_eval(&scope,"class HTPause; def hash(); 7; end; def eql?(other); true; end; end; "
        "key=HTPause.new; probe=HTPause.new; h={key=>42}; done=0; f=Fiber.new {begin; h[probe]; ensure; done=1; end}; binding",NULL);
    (void)ht_eval(&scope,"class HTPause; def hash(); Fiber.yield(:hash); 7; end; end",NULL);
    HT(rb_is_symbol(ht_value(&scope,ht_eval(&scope,"f.resume",&b))));
    (void)ht_eval(&scope,"h[:added]=9",&b); ht_collect(s,&t);
    ht_number(&scope,"f.resume",&b,42); ht_number(&scope,"done",&b,1);
    b=ht_eval(&scope,"h=Hash.new {|hash,key| Fiber.yield(key); hash[key]=42}; f=Fiber.new {h[:paused]}; binding",NULL);
    HT(rb_is_symbol(ht_value(&scope,ht_eval(&scope,"f.resume",&b))));
    (void)ht_eval(&scope,"h[:other]=9",&b); ht_collect(s,&t);
    ht_number(&scope,"f.resume",&b,42); ht_number(&scope,"h[:paused]",&b,42);
    ht_close(&t,&scope);
}
static void ht_frozen_keys(void) {
    ht_tracker t={0}; rb_handle_scope scope,keys; rb_state *s=ht_open(&t,&scope);
    rb_handle first; rb_value key,again; uint32_t i;
    ht_collect(s,&t); HT(!s->fstring_count);
    {
        rb_handle source=ht_root(&scope,rb_string_new(s,"sweep",5));
        rb_string *text=(rb_string *)rb_header_of(ht_value(&scope,source));
        uint64_t hash=rb_hash_string_code(text);
        t.deny=t.calls+2;
        HT(rb_frozen_string(s,text,hash)==RB_UNDEF && !s->fstrings);
        t.deny=0; s->pending_error=RB_NIL;
        key=rb_frozen_string(s,text,hash); HT(key!=RB_UNDEF);
        /* An unswept white entry must never be handed to a new caller. */
        do { rb_gc_step(s,1); } while (s->gc.phase!=RB_GC_SWEEP);
        again=rb_frozen_string(s,text,hash);
        HT(again!=RB_UNDEF && again!=key && s->fstring_count==2);
        (void)ht_root(&scope,again); ht_collect(s,&t);
        HT(s->fstring_count==1 && rb_frozen_string(s,text,hash)==again);
        HT(rb_scope_close(&scope)==RB_OK); ht_collect(s,&t);
        HT(!s->fstring_count && rb_scope_open(s,&scope)==RB_OK);
    }
    first=ht_eval(&scope,"{'keep'=>0}.keys[0]",NULL);
    key=ht_value(&scope,first);
    HT(rb_scope_open(s,&keys)==RB_OK);
    for (i=1;i<=64;++i) {
        char bytes[2]={'k',(char)i};
        rb_string *text=(rb_string *)rb_header_of(rb_string_new(s,bytes,sizeof(bytes)));
        uint64_t hash=rb_hash_string_code(text);
        if (s->fstring_count==s->fstring_capacity) {
            /* Deny bucket growth after allocating the unpublished String. */
            t.deny=t.calls+2;
            HT(rb_frozen_string(s,text,hash)==RB_UNDEF && s->pending_error==s->core[RB_CORE_OOM]);
            t.deny=0; s->pending_error=RB_NIL;
            HT(s->fstring_count==i);
        }
        again=rb_frozen_string(s,text,hash); HT(again!=RB_UNDEF);
        (void)ht_root(&keys,again);
        HT(rb_frozen_string(s,text,hash)==again);
    }
    ht_collect(s,&t); HT(s->fstring_count==65);
    HT(rb_scope_close(&keys)==RB_OK);
    ht_collect(s,&t); HT(s->fstring_count==1);
    HT(ht_value(&scope,ht_eval(&scope,"h={}; h['keep']=1; h.keys[0]",NULL))==key);
    HT(rb_scope_close(&scope)==RB_OK); ht_collect(s,&t);
    HT(!s->fstring_count && !s->fstrings && !s->fstring_capacity);
    rb_close(s); HT(!t.bytes);
}
static size_t ht_fault(size_t fail) {
    ht_tracker t={0}; rb_handle_scope scope; rb_state *s=ht_open(&t,&scope);
    rb_handle b,p,out; size_t start,calls; rb_status status;
    b=ht_eval(&scope,
        "class HTFault; def hash(); 'hash'+'!'; 7; end; def eql?(other); 'equal'+'!'; true; end; end; "
        "class HTParked; def hash(); 7; end; def eql?(other); Fiber.yield(:parked); true; end; end; "
        "stored=HTFault.new; query=HTFault.new; parked=HTParked.new; h={stored=>40,:a=>1,:b=>2,:c=>3}; "
        "n=0; done=0; finished=0; reader=proc {n}; "
        "f=Fiber.new {begin; h[parked]; n=n+1; ensure; finished=9; end}; "
        "p=proc {begin; h['new'+'key']='new'+'value'; h[query]; ensure; done=7; end}; binding",NULL);
    (void)ht_eval(&scope,"f.resume",&b); p=ht_eval(&scope,"p",&b); ht_collect(s,&t);
    start=t.calls; if (fail) t.deny=start+fail;
    status=rb_call(&scope,p,"call",0,NULL,&out); calls=t.calls-start;
    HT(status==(fail ? RB_OOM : RB_OK)); ht_idle(s); ht_collect(s,&t); t.deny=0;
    HT(ht_value(&scope,ht_call(&scope,p,"call",0,NULL))==rb_fixnum(40));
    ht_number(&scope,"done",&b,7); ht_number(&scope,"finished",&b,0);
    (void)ht_eval(&scope,"n=40; h[stored]=42; class HTParked; def eql?(other); true; end; end",&b);
    ht_collect(s,&t); ht_number(&scope,"f.resume",&b,41);
    ht_number(&scope,"reader.call",&b,41); ht_number(&scope,"finished",&b,9);
    ht_collect(s,&t); ht_close(&t,&scope); return calls;
}
void rb_test_hash(void) {
    size_t i,count; ht_semantics(); ht_storage(); ht_growth(); ht_callbacks(); ht_frozen_keys(); count=ht_fault(0);
    for (i=1;i<=count;++i) (void)ht_fault(i);
    printf("Hash callbacks/defaults, key equality/hash, mutation/reentry, retained Fiber/Binding, and %zu persistent OOM checks: passed\n",count);
}
