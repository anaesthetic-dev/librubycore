/* Close and replace both provisional cells, keep the original rest Array,
 * then arm denial just before returning the conversion source to the header. */
typedef struct hr_case { const char *setup,*edit,*failed,*done; } hr_case;
typedef struct hr_cut { ar_tracker *t; size_t point,start; int transient; const char *edit; } hr_cut;
static rb_status hr_stash(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *ctx) {
    hr_cut *cut=ctx; rb_state *s=scope->state; rb_fiber *f=s->current; rb_handle b,v; uint32_t i=f->frame_count; (void)self;
    while(i && !(f->frames[i-1].code && (f->frames[i-1].code->flags & C_DECOMPOSE))) --i;
    AR(i && argc==2); --i; AR(f->frames[i].pc==0 && f->frames[i].handler==RB_NO_INDEX && rb_decompose_header(f->frames[i].code));
    AR(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK);
    AR(rb_materialize_binding(s,i,&b)==RB_OK && rb_call(scope,args[1],"<<",1,&b,&v)==RB_OK);
    AR(rb_eval(scope,cut->edit,strlen(cut->edit),&b,&v)==RB_OK); rb_collect(s); *out=args[0];
    cut->start=cut->t->calls; if(cut->point){cut->t->transient=cut->transient; cut->t->deny=cut->start+cut->point;}
    return RB_OK;
}
static size_t hr_fault(const hr_case *test,size_t point,int transient) {
    ar_tracker t={0}; hr_cut cut={&t,point,0,transient,test->edit}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope);
    rb_handle b,p,o,out; rb_status st; size_t n;
    AR(rb_define_native(s,"hr_stash",hr_stash,&cut)==RB_OK);
    b=ar_eval(&scope,"class HrStash<Hash; private; def to_ary(); hr_stash(self[:source],self[:bag]); end; end; "
        "bag=[]; src=[1,2,3,4,5,6,7,8,9,10]; o=HrStash.new; o[:bag]=bag; o[:source]=src; binding",NULL);
    p=ar_eval(&scope,test->setup,&b); o=ar_eval(&scope,"o",&b); ar_collect(s,&t); st=rb_call(&scope,p,"call",1,&o,&out);
    AR(cut.start); n=t.calls-cut.start;
    if(point){AR(st==RB_OOM && s->pending_error==s->core[RB_CORE_OOM]); ar_idle(s); ar_collect(s,&t); t.deny=0; cut.point=0;
        ar_true(&scope,test->failed,&b);
        st=rb_call(&scope,p,"call",1,&o,&out);}
    AR(st==RB_OK); ar_collect(s,&t);
    ar_true(&scope,test->done,&b);
    ar_close(&t,&scope); return n;
}
static void hr_shape(rb_handle_scope *scope) {
    rb_handle h=ar_eval(scope,"proc {|a,*r;s| r}",NULL); rb_code *c=((rb_proc *)rb_header_of(ar_value(scope,h)))->code;
    rb_state *s=scope->state; rb_parameters p; unsigned char *map=c->metadata+c->argmap_offset;
    size_t i; uint32_t offset=c->argmap_offset; unsigned char *mode=(unsigned char *)c->words+2*rb_code_width(c);
    AR(rb_decompose_header(c) && rb_code_word(c,2)==1 && rb_parameters_read(s,c,&p)==RB_OK && p.rest==1 && p.pre==1);
    for(i=0;i<2*sizeof(rb_parameter);++i){map[i]^=1; AR(rb_parameters_read(s,c,&p)==RB_EXCEPTION); map[i]^=1;}
    c->argmap_offset=c->metadata_bytes; AR(rb_parameters_read(s,c,&p)==RB_EXCEPTION); c->argmap_offset=offset;
    *mode=0; AR(rb_parameters_read(s,c,&p)==RB_EXCEPTION); *mode=1; c->flags^=C_ARGMAP;
    AR(rb_parameters_read(s,c,&p)==RB_EXCEPTION); c->flags^=C_ARGMAP; AR(rb_parameters_read(s,c,&p)==RB_OK);
}
static void hr_tests(void) {
    static const hr_case one={"proc {|h,*r;old| r}","old=r; old<<:saved; h=:before; r=:before",
        "bag.size==1 && bag[0].eval('h==:before && r==:before && old==[:saved]') && src.size==10",
        "k=bag.size-1; bag[k].eval('r<<11; old==[:saved] && h==1 && r==[2,3,4,5,6,7,8,9,10,11]') && src.size==10"};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,park; size_t i,n; unsigned calls=0;
    hr_shape(&scope);
    ar_true(&scope,"p=proc {|h,*r| [h,r]}; o={}; def o.to_ary(); [40,2]; end; a=[40,2]; "
        "p.call(o)==[40,[2]] && p.call(o,**{})==[o,[]] && p.call(a)==[40,[2]] && p.call(a,**nil)==[a,[]] && "
        "p.call(k:1)==[{k:1},[]] && p.call(o,9)==[o,[9]] && lambda {|h,*r| [h,r]}.call(o)==[o,[]]",NULL);
    ar_true(&scope,"x=[3]; a=[1,x]; o={}; o[:ary]=a; def o.to_ary(); self[:ary]; end; p=proc {|h,*r| r}; t=p.call(o); "
        "t<<5; t[0]<<4; p.call(a)==[[3,4]] && a==[1,[3,4]] && t==[[3,4],5]",NULL);
    b=ar_eval(&scope,"class HrWait; def to_ary(); v=3; Fiber.yield(binding); [40,v,9]; end; end; "
        "f=Fiber.new do |_x,*_x;b| if b==nil; b=binding; Fiber.yield(b); redo; end; _x+b.eval('_x')[0]; end; binding",NULL);
    park=ar_eval(&scope,"f.resume(HrWait.new)",&b); ar_collect(s,&t); ar_number(&scope,"v=1",&park,1);
    park=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_true(&scope,"_x==[1,9] && (_x=[2])==[2]",&park); ar_number(&scope,"f.resume",&b,42);
    AR(rb_define_native(s,"hr_exit",tc_native,&calls)==RB_OK);
    ar_true(&scope,"class HrExit<Hash; def to_ary(); begin; hr_exit(self[:home]); ensure; self[:t]<<:hook; end; end; end; "
        "def hr_home(o,t); o[:home]=binding; p=proc do |h,*r| t<<:body; ensure; t<<:block; end; "
        "begin; p.call(o); ensure; t<<:outer; end; 0; end; o=HrExit.new; t=[]; o[:t]=t; [hr_home(o,t),t]==[42,[:hook,:outer]]",NULL);
    AR(calls==1); ar_close(&t,&scope); n=hr_fault(&one,0,0); AR(n>=3);
    for(i=1;i<=n;++i){(void)hr_fault(&one,i,0); (void)hr_fault(&one,i,1);}
    printf("Head/rest blocks: private conversion, fresh tails, closed header rollback and %zu post-callback denial checks passed\n",2*n);
}
