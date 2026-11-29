/* Check the zero-head chain at each packed width; always restore before a call. */
static void oo_widths(rb_handle_scope *scope) {
    const unsigned padding[]={0,70,16384}; const char start[]="proc do |a=(if true; 40; else; ";
    const char end[]="1; end),b=(g=a+1);again| unless again; again=true; b=b+1; redo; end; b; ensure; nil; end";
    rb_handle o=ar_eval(scope,"o={}; def o.to_ary(); []; end; o",NULL),a=ar_eval(scope,"[40,41]",NULL),p,out;
    size_t i,j; rb_code *c; rb_parameters params; rb_parameter *map;
    for(i=0;i<3;++i){size_t at=sizeof(start)-1; char *text=malloc(at+4*padding[i]+sizeof(end)); uint32_t pc,body;
        AR(text); memcpy(text,start,at); for(j=0;j<padding[i];++j){memcpy(text+at,"nil;",4); at+=4;} memcpy(text+at,end,sizeof(end));
        p=ar_eval(scope,text,NULL); free(text); c=((rb_proc *)rb_header_of(ar_value(scope,p)))->code;
        AR(rb_code_width(c)==(i ? 1u<<i : RB_CODE_MIN_WIDTH) && rb_parameters_read(scope->state,c,&params)==RB_OK && !params.pre && params.optional==2);
        pc=rb_code_word(c,2); body=rb_decompose_header(c); map=(rb_parameter *)(void *)(c->metadata+c->argmap_offset);
        AR(body==rb_code_word(c,pc+2) && body>pc && (i!=2 || pc>UINT16_MAX) && !map[0].local && !map[0].default_pc && map[1].default_pc==pc);
        {const uint32_t ix[]={1,2,2,3,pc-4,pc+2,pc+3,body-4,body}; const uint32_t bad[]={1,8,pc-1,1,OP_GET,pc+8,0,OP_GET,OP_FINISH};
         for(j=0;j<sizeof(ix)/sizeof(*ix);++j){uint32_t old=rb_code_word(c,ix[j]); test_set_word(c,ix[j],bad[j]); AR(!rb_decompose_header(c)); test_set_word(c,ix[j],old);}}
        map[0].local=1; AR(!rb_decompose_header(c)); map[0].local=0;
        map[0].default_pc=pc; AR(!rb_decompose_header(c)); map[0].default_pc=0;
        {uint32_t save=map[1].local; map[1].local=0; test_set_word(c,pc+1,0); AR(!rb_decompose_header(c)); map[1].local=save; test_set_word(c,pc+1,save);}
        AR(rb_call(scope,p,"call",1,&o,&out)==RB_OK && ar_value(scope,out)==rb_fixnum(42));
        AR(rb_call(scope,p,"call",1,&a,&out)==RB_OK && ar_value(scope,out)==rb_fixnum(42));}
    p=ar_eval(scope,"proc {|a=(g=7);x,y| a}",NULL); c=((rb_proc *)rb_header_of(ar_value(scope,p)))->code;
    AR(!(c->flags & C_DECOMPOSE)); c->flags|=C_DECOMPOSE; AR(!rb_decompose_header(c) && rb_parameters_read(scope->state,c,&params)==RB_EXCEPTION); c->flags&=~C_DECOMPOSE;
    AR(rb_call(scope,p,"call",1,&a,&out)==RB_OK && ar_value(scope,out)==ar_value(scope,a));
}
/* Leave the scalar reachable only through the first optional slot. A successful
 * empty conversion must clear it before a default reads its own physical cell. */
static void oo_root(rb_handle_scope *scope,ar_tracker *t) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_handle_scope tmp; rb_handle h,o; rb_value v; rb_proc *p;
    h=ar_eval(scope,"proc {|a=(if binding.eval('a')==nil; 40; else; 0; end),b=a+2| b}",NULL); p=(rb_proc *)rb_header_of(ar_value(scope,h));
    AR(rb_scope_open(s,&tmp)==RB_OK); o=ar_eval(&tmp,"class OoRoot; private; def to_ary(); []; end; end; OoRoot.new",NULL);
    AR(rb_stack_reserve(s,64,8,8)==RB_OK); f->value_count=1; rb_root_store(s,&f->values[0],ar_value(&tmp,o));
    AR(rb_push_proc(s,p,1,0,RB_NO_INDEX)==RB_OK && !f->frames[0].pc && f->frames[0].argc==1 && rb_local_get(s,0,0)==ar_value(&tmp,o));
    AR(f->values[f->frames[0].base+p->code->local_count]==RB_UNDEF); f->values[0]=RB_NIL; AR(rb_scope_close(&tmp)==RB_OK); ar_collect(s,t);
    AR(rb_run(s,0,&v)==RB_OK && v==rb_fixnum(42)); f->value_count=0;
}
typedef struct oo_trace {ar_tracker *t; unsigned calls; uint64_t serial;} oo_trace;
static rb_status oo_move(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *ctx) {
    oo_trace *tr=ctx; rb_state *s=scope->state; rb_fiber *f=s->current; uint32_t i=f->frame_count,pc; rb_handle b,v; (void)self;
    while(i && !(f->frames[i-1].code && (f->frames[i-1].code->flags & C_DECOMPOSE))) --i;
    AR(i && argc==1 && f!=s->main_fiber); --i; pc=f->frames[i].pc;
    if(!tr->calls){AR(!pc && rb_local_get(s,i,0)==ar_value(scope,args[0])); tr->serial=f->frames[i].invocation;}
    else{uint32_t second=rb_code_word(f->frames[i].code,2); AR(pc>4 && pc<rb_decompose_header(f->frames[i].code) && ((pc<second)==(tr->calls==1)));}
    AR(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK); ar_collect(s,tr->t);
    AR(rb_materialize_binding(s,i,&b)==RB_OK && rb_eval(scope,"a",1,&b,&v)==RB_OK);
    AR(ar_value(scope,v)==ar_value(scope,args[0]) && f->frames[i].invocation==tr->serial && f->frames[i].pc==pc); ++tr->calls; *out=args[0]; return RB_OK;
}
static void oo_state(rb_handle_scope *scope,ar_tracker *t) {
    rb_state *s=scope->state; oo_trace tr={t,0,0}; unsigned exits=0; rb_handle b,h;
    AR(rb_define_native(s,"oo_move",oo_move,&tr)==RB_OK && rb_define_native(s,"oo_exit",wo_transfer,&exits)==RB_OK);
    b=ar_eval(scope,"class OoPark; def to_ary(); oo_move(self); ary=[9]; Fiber.yield(binding); ary; end; end; f=Fiber.new do |a=(oo_move(nil); g=1; Fiber.yield(binding); g),b=(oo_move(a); k=a; Fiber.yield(binding); k);again| "
        "unless again; again=true; Fiber.yield(binding); redo; end; [a,b,g,k]; end; binding",NULL);
    h=ar_eval(scope,"f.resume(OoPark.new)",&b); ar_collect(s,t); (void)ar_eval(scope,"ary=[]",&h);
    h=ar_eval(scope,"f.resume",&b); ar_collect(s,t); ar_true(scope,"a==nil && b==nil && g==1 && (g=6)==6",&h);
    h=ar_eval(scope,"f.resume",&b); ar_collect(s,t); ar_true(scope,"a==6 && k==6 && b==nil && (k=7)==7",&h);
    h=ar_eval(scope,"f.resume",&b); ar_collect(s,t); ar_true(scope,"b==7 && (b=42)==42",&h); ar_true(scope,"f.resume==[6,42,6,7]",&b); AR(tr.calls==3);
    ar_true(scope,"def oo_home(o,t); home=binding; begin; proc do |a=(begin; t<<binding; oo_exit(home); ensure; t<<:a; end),b=(begin; t<<binding; oo_exit(home); ensure; t<<:b; end)| t<<:body; ensure; t<<:body_exit; end.call(o); ensure; t<<:outer; end; end; "
        "o={}; def o.to_ary(); self[:src]; end; o[:src]=[]; t=[]; v=oo_home(o,t); o[:src]=[false]; u=[]; w=oo_home(o,u); v==42 && w==42 && t.size==3 && u.size==3 && t[0].eval('[a,b]')==[nil,nil] && u[0].eval('[a,b]')==[false,nil] && t[1]==:a && u[1]==:b && t[2]==:outer && u[2]==:outer",NULL);
    AR(exits==2); ar_true(scope,"o={}; o[:n]=0; def o.to_ary(); self[:n]=self[:n]+1; if self[:n]==1; [self[:p].call(self)]; else; []; end; end; n=0; p=proc {|a=(n=n+1; 40),b=(n=n+1; 1)| a+b}; o[:p]=p; p.call(o)==42 && n==3 && o[:n]==2",NULL);
}
static rb_status oo_cut(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *ctx) {
    hr_cut *c=ctx; (void)scope; (void)self; AR(argc==1); *out=args[0]; c->start=c->t->calls;
    if(c->point){c->t->transient=c->transient; c->t->deny=c->start+c->point;} return RB_OK;
}
/* Modes 0/1 deny from API entry, including claimed missing dispatch and
 * allocation of TypeError. Mode 2 arms only after default zero saved its Binding. */
static size_t oo_fault(unsigned mode,size_t point,int transient) {
    ar_tracker t={0}; hr_cut cut={&t,point,0,transient,NULL}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,p,o,v; rb_status st; size_t n;
    AR(rb_define_native(s,"oo_cut",oo_cut,&cut)==RB_OK);
    b=ar_eval(&scope,"class OoClaim<Hash; def respond_to_missing?(n,priv); priv && n==:to_ary; end; def method_missing(n); if self[:src]==false; false; else; []; end; end; end; o=OoClaim.new; bag=[]; binding",NULL);
    o=ar_eval(&scope,mode==1 ? "o[:src]=false; o" : "o[:src]=[]; o",&b);
    p=ar_eval(&scope,mode==2 ? "proc {|a=(bag<<binding; oo_cut(40)),b=(k=a; [k])| b}" : "proc {|a=(g=40),b=g+2| b}",&b);
    ar_collect(s,&t); if(mode!=2){rb_fiber *f=s->current; AR(rb_stack_reserve(s,257,17,17)==RB_OK); rb_stack_trim(s,f);
        AR(!f->value_capacity && !f->frame_capacity && !f->cont_capacity); cut.start=t.calls; if(point){t.transient=transient; t.deny=cut.start+point;}}
    st=rb_call(&scope,p,"call",1,&o,&v); AR(cut.start); n=t.calls-cut.start;
    if(point){AR(st==RB_OOM); ar_idle(s); ar_collect(s,&t); t.deny=0; cut.point=0;
        if(mode==2) ar_true(&scope,"bag.size==1 && bag[0].eval('[a,k,b]')==[40,40,nil]",&b);
        st=rb_call(&scope,p,"call",1,&o,&v);}
    if(mode==1){AR(st==RB_EXCEPTION && rb_header_of(ar_value(&scope,v))->klass==(rb_class *)rb_header_of(s->core[RB_CORE_TYPE_ERROR]));
        (void)ar_eval(&scope,"o[:src]=[]",&b); st=rb_call(&scope,p,"call",1,&o,&v);}
    AR(st==RB_OK); if(mode==2){ar_collect(s,&t); ar_true(&scope,"i=bag.size-1; bag[i].eval('[a,k,b]')==[40,40,[40]]",&b);}else AR(ar_value(&scope,v)==rb_fixnum(42));
    ar_close(&t,&scope); return n;
}
static void oo_tests(void) {
    const char *src="proc {|a=(g=40),b=(k=proc {g}),c=k.call+2| c}.call([])";
    const char *edit="raise('entry') unless a==o && b==nil; a=:a; b=:b; gap=:gap; k=:k";
    hr_case empty={"o[:source]=[]; proc {|a=(gap=a; [gap]),b=(k=a; [k])| b}",edit,NULL,"i=bag.size-1; bag[i].eval('[a,gap,b,k]')==[[nil],nil,[[nil]],[nil]]"};
    const hr_case decline={"o[:source]=nil; proc {|a=(gap=a),b=(k=a)| b}",edit,NULL,"bag[0].eval('[a,gap,b,k]')==[:a,:gap,:a,:a]"};
    ar_tracker t={0}; rb_handle_scope scope; size_t i,n,compiler,total=0,post; unsigned mode; (void)ar_open(&t,&scope);
    dc_limit(&scope,0); oo_widths(&scope); oo_root(&scope,&t); oo_state(&scope,&t);
    ar_true(&scope,"class NilClass; def to_ary(); [40,2]; end; end; class FalseClass; def to_ary(); [6,7]; end; end; p=proc {|a=1,b=2| [a,b]}; q=proc {|a=42;g| a}; "
        "p.call==[1,2] && p.call(nil)==[40,2] && p.call(false)==[6,7] && q.call(nil)==nil && q.call(false)==false && q.call([])==[] && p.call([3,4],**{})==[[3,4],2]",NULL);
    ar_close(&t,&scope); AR(!hr_fault(&decline,0,0)); post=hr_fault(&empty,0,0); AR(post==4);
    for(i=1;i<=post;++i){empty.failed=i<=2 ? "bag[0].eval('[a,gap,b,k]')==[nil,nil,nil,:k]" : "bag[0].eval('[a,gap,b,k]')==[[nil],nil,nil,[nil]]";
        (void)hr_fault(&empty,i,0); (void)hr_fault(&empty,i,1);}
    compiler=ar_compile_fault(src,0,0); for(i=1;i<=compiler;++i){(void)ar_compile_fault(src,i,0); (void)ar_compile_fault(src,i,1);}
    for(mode=0;mode<3;++mode){n=oo_fault(mode,0,0); AR(n && (mode!=2 || n==2)); total+=n; for(i=1;i<=n;++i){(void)oo_fault(mode,i,0); (void)oo_fault(mode,i,1);}}
    printf("Optional-only blocks: scalar identity, slot-zero roots and ordered stores; %zu compiler + %zu execution denial checks passed\n",2*compiler,2*(total+post));
}
