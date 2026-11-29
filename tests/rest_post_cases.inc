/* Fiber entry discards its input window. Exercise the same boundary directly,
 * with the temporary API root closed before collecting the provisional frame. */
static void wp_root_entry(rb_handle_scope *scope,ar_tracker *t,const char *src,uint32_t leading,uint32_t trailing) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_handle_scope tmp; rb_handle h,o; rb_value receiver,result;
    rb_proc *p; rb_code *c; rb_frame *frame; rb_parameters args; unsigned char *post;
    h=ar_eval(scope,src,NULL); p=(rb_proc *)rb_header_of(ar_value(scope,h)); c=p->code;
    AR(rb_parameters_read(s,c,&args)==RB_OK && args.pre==leading && args.rest==leading && args.post==trailing && rb_code_word(c,3)==trailing);
    post=(unsigned char *)c->words+3*rb_code_width(c); *post=0; AR(!rb_decompose_header(c)); *post=(unsigned char)(trailing+1); AR(!rb_decompose_header(c)); *post=(unsigned char)trailing;
    { unsigned char *map=c->metadata+c->argmap_offset; size_t i; for(i=0;i<(leading+1+trailing)*sizeof(rb_parameter);++i){map[i]^=1; AR(!rb_decompose_header(c)); map[i]^=1;} }
    AR(rb_scope_open(s,&tmp)==RB_OK); o=ar_eval(&tmp,"class RpOnly; private; def to_ary(); [40,2]; end; end; RpOnly.new",NULL);
    receiver=ar_value(&tmp,o); AR(rb_stack_reserve(s,64,8,8)==RB_OK); f->value_count=1; rb_root_store(s,&f->values[0],receiver);
    AR(rb_push_proc(s,p,1,0,RB_NO_INDEX)==RB_OK && f->frame_count==1); frame=&f->frames[0];
    AR(!frame->pc && rb_type(rb_local_get(s,0,leading),RB_T_ARRAY) && rb_local_get(s,0,leading ? 0 : 1)==receiver && f->values[frame->base+c->local_count]==RB_UNDEF);
    {uint32_t i; for(i=0;i<leading+1+trailing;++i) if(i!=leading && i!=(leading ? 0u : 1u)){AR(rb_local_get(s,0,i)==RB_NIL);}}
    f->values[0]=RB_NIL; AR(rb_scope_close(&tmp)==RB_OK); ar_collect(s,t);
    AR(rb_run(s,0,&result)==RB_OK && result==rb_fixnum(42)); f->value_count=0;
}
static void rp_entry(rb_handle_scope *scope,ar_tracker *t,uint32_t leading) {
    wp_root_entry(scope,t,leading ? "proc {|h,*r,z| h+z}" : "proc {|*r,z| r[0]+z}",leading,1);
}
static void rp_tests(void) {
    static const char edit[]="raise('provisional') unless r==[] && z==o; old=r; old<<:kept; r=:prefix; z=:last";
    static const char failed[]="bag.size==1 && bag[0].eval('[r,z,old]')==[:prefix,:last,[:kept]]";
    static const hr_case cases[]={
        {"o[:source]=[]; proc {|*r,z;old| r}",edit,failed,"k=bag.size-1; bag[k].eval('r<<9; [r,z,old]')==[[9],nil,[:kept]] && o[:source]==[]"},
        {"proc {|*r,z;old| z}",edit,failed,"k=bag.size-1; bag[k].eval('r<<0; [r,z,old]')==[[1,2,3,4,5,6,7,8,9,0],10,[:kept]] && src.size==10"},
        {"o[:source]=nil; proc {|*r,z;old| z}",edit,failed,"bag.size==1 && bag[0].eval('[r,z,old]')==[:prefix,:last,[:kept]]"}};
    static const char *const excluded[]={"proc {|*,z| z}","proc {|*r| r}","proc {|*r,y,z,&b| z}","proc {|a,*,z| z}",
        "proc {|*r,z,&b| b}","proc {|*r,z,k:| k}","->(*r,z){z}"};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,park; size_t i,k,n,total=0; unsigned calls=0;
    rp_entry(&scope,&t,0);
    for(i=0;i<sizeof(excluded)/sizeof(excluded[0]);++i){rb_handle h=ar_eval(&scope,excluded[i],NULL);
        AR(!(((rb_proc *)rb_header_of(ar_value(&scope,h)))->code->flags & C_DECOMPOSE));}
    ar_true(&scope,"o={}; def o.to_ary(); [4,5,6]; end; p=proc {|*r,z| [r,z]}; p.call(o)==[[4,5],6] && "
        "p.call(o,**{})==[[],o] && p.call([1,2],**nil)==[[],[1,2]] && p.call(7,k:2)==[[7],{k:2}] && "
        "lambda {|*r,z| [r,z]}.call(o)==[[],o] && begin; lambda {|*r,z| r}.call; false; rescue ArgumentError; true; end",NULL);
    b=ar_eval(&scope,"class RpPark; def respond_to_missing?(n,p); Fiber.yield(n); true; end; def method_missing(n); x=1; Fiber.yield(binding); [x,4]; end; end; "
        "f=Fiber.new do |*_x,_x;b| if b==nil; b=proc {_x}; Fiber.yield(binding); redo; end; b.call[0]+binding.eval('_x'); end; binding",NULL);
    ar_true(&scope,"f.resume(RpPark.new)==:to_ary",&b); ar_collect(s,&t); park=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_number(&scope,"x=40",&park,40);
    park=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_number(&scope,"_x=2",&park,2); ar_number(&scope,"f.resume",&b,42);
    AR(rb_define_native(s,"rp_leave",tc_native,&calls)==RB_OK);
    ar_true(&scope,"class RpExit<Hash; def to_ary(); begin; rp_leave(self[:home]); ensure; self[:t]<<:hook; end; end; end; "
        "def rp_home(o,t); o[:home]=binding; p=proc do |*r,z| t<<:body; ensure; t<<:inner; end; begin; p.call(o); ensure; t<<:outer; end; 0; end; "
        "o=RpExit.new; t=[]; o[:t]=t; [rp_home(o,t),t]==[42,[:hook,:outer]]",NULL);
    AR(calls==1); ar_close(&t,&scope);
    for(k=0;k<3;++k){n=hr_fault(&cases[k],0,0); if(k==2){AR(!n); continue;} AR(n>=(k ? 4u : 1u));
        for(i=1;i<=n;++i){(void)hr_fault(&cases[k],i,0); (void)hr_fault(&cases[k],i,1);} total+=2*n;}
    printf("Rest/post blocks: rooted post receiver, closed and parked slots and %zu prefix allocation denial checks passed\n",total);
}
