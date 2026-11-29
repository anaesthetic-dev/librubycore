/* The optional header reuses its first expression temporary only at PC zero.
 * A saved Binding must see the actual argument cells, never the request marker. */
static void oh_entry(rb_handle_scope *scope,ar_tracker *t) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_handle_scope tmp; rb_handle h,o;
    rb_value recv,v; rb_proc *p; rb_code *c; rb_parameters params; uint32_t body; unsigned char *map; size_t i;
    h=ar_eval(scope,"proc do |h,v=h+2| v; ensure; nil; end",NULL); p=(rb_proc *)rb_header_of(ar_value(scope,h)); c=p->code;
    body=rb_decompose_header(c); AR(body>4 && body==rb_code_word(c,2) && rb_code_word(c,0)==OP_DEFAULT && rb_code_word(c,body)==OP_ENTER);
    AR(rb_parameters_read(s,c,&params)==RB_OK && params.pre==1 && params.optional==1 && params.rest==RB_NO_INDEX && !params.post);
    AR(rb_code_width(c)==RB_CODE_MIN_WIDTH); map=c->metadata+c->argmap_offset;
    for(i=0;i<2*sizeof(rb_parameter);++i){map[i]^=1; AR(!rb_decompose_header(c)); map[i]^=1;}
    {const uint32_t at[]={0,1,2,2,2,3,body-4,body-3,body-2,body-1,body};
     const uint32_t bad[]={OP_DECOMPOSE,0,4,body-1,c->word_count,1,OP_GET,c->register_count,1,c->local_count,OP_FINISH};
     for(i=0;i<sizeof(at)/sizeof(*at);++i){uint32_t old=rb_code_word(c,at[i]); test_set_word(c,at[i],bad[i]); AR(!rb_decompose_header(c)); test_set_word(c,at[i],old);}}
    AR(rb_scope_open(s,&tmp)==RB_OK); o=ar_eval(&tmp,"class OhOnly; private; def to_ary(); [40]; end; end; OhOnly.new",NULL);
    recv=ar_value(&tmp,o); AR(rb_stack_reserve(s,64,8,8)==RB_OK); f->value_count=1; rb_root_store(s,&f->values[0],recv);
    AR(rb_push_proc(s,p,1,0,RB_NO_INDEX)==RB_OK && rb_local_get(s,0,0)==recv && rb_local_get(s,0,1)==RB_NIL);
    AR(f->values[f->frames[0].base+c->local_count]==RB_UNDEF); f->values[0]=RB_NIL; AR(rb_scope_close(&tmp)==RB_OK); ar_collect(s,t);
    AR(rb_run(s,0,&v)==RB_OK && v==rb_fixnum(42)); f->value_count=0;
}
static void oh_tests(void) {
    static const char edit[]="raise('provisional') unless h==o && v==nil; h=:old; v=:edited";
    static const hr_case short_arg={"o[:source]=[40]; proc {|h,v=[h,2]| v}",edit,
        "bag.size==1 && bag[0].eval('[h,v]')==[40,nil]","k=bag.size-1; bag[k].eval('[h,v]')==[40,[40,2]]"};
    static const hr_case supplied={"o[:source]=[40,nil]; proc {|h,v=raise('default')| v}",edit,NULL,"bag[0].eval('[h,v]')==[40,nil]"};
    static const hr_case decline={"o[:source]=nil; proc {|h,v=h| v}",edit,NULL,"bag[0].eval('[h,v]')==[:old,:old]"};
    static const char *const excluded[]={"proc {|v=1| v}","proc {|v=1,h| h}","proc {|v=1,z=2,*r| v}","proc {|h,v=1,*r| r}",
        "proc {|h,v=1,k:| k}","proc {|h,v=1,&b| b}","->(h,v=1){v}"};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,park; unsigned calls=0; size_t n,i;
    oh_entry(&scope,&t);
    for(i=0;i<sizeof(excluded)/sizeof(excluded[0]);++i){rb_handle h=ar_eval(&scope,excluded[i],NULL); AR(!(((rb_proc *)rb_header_of(ar_value(&scope,h)))->code->flags & C_DECOMPOSE));}
    ar_true(&scope,"t=[]; o={}; o[:t]=t; def o.to_ary(); self[:t]<<1; [4,nil]; end; p=proc {|h,v=(t<<2; h)| [h,v]}; "
        "p.call(o)==[4,nil] && p.call(o,**{})==[o,o] && p.call([4,5],**nil)==[[4,5],[4,5]] && p.call(k:1)==[{k:1},{k:1}] && "
        "p.call(o,false)==[o,false] && lambda {|h,v=h| [h,v]}.call(o)==[o,o] && t==[1,2,2,2]",NULL);
    b=ar_eval(&scope,"class OhWait; def to_ary(); a=[1]; Fiber.yield(binding); a; end; end; f=Fiber.new do |h,v=(Fiber.yield(binding); h+2);seen| "
        "if seen==nil; seen=true; Fiber.yield(binding); redo; end; [h,v]; end; binding",NULL);
    park=ar_eval(&scope,"f.resume(OhWait.new)",&b); ar_collect(s,&t); (void)ar_eval(&scope,"a=[7]",&park);
    park=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_true(&scope,"h==7 && v==nil && (h=40)==40",&park);
    park=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_true(&scope,"h==40 && v==42 && (v=nil)==nil",&park); ar_true(&scope,"f.resume==[40,nil]",&b);
    AR(rb_define_native(s,"oh_exit",tc_native,&calls)==RB_OK);
    ar_true(&scope,"class OhExit<Hash; def to_ary(); begin; oh_exit(self[:home]); ensure; self[:t]<<:hook; end; end; end; "
        "def oh_home(o,t); o[:home]=binding; p=proc do |h,v=(t<<:default)| t<<:body; ensure; t<<:inner; end; begin; p.call(o); ensure; t<<:outer; end; end; "
        "t=[]; o=OhExit.new; o[:t]=t; [oh_home(o,t),t]==[42,[:hook,:outer]]",NULL); AR(calls==1); ar_close(&t,&scope);
    n=hr_fault(&short_arg,0,0); AR(n>=2); for(i=1;i<=n;++i){(void)hr_fault(&short_arg,i,0); (void)hr_fault(&short_arg,i,1);}
    AR(hr_fault(&supplied,0,0)==0 && hr_fault(&decline,0,0)==0);
    printf("Head/optional blocks: rooted conversion, captured defaults, redo and %zu default allocation denial checks passed\n",2*n);
}
