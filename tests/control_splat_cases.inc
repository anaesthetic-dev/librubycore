/* Semantic and retained-graph oracles. No reference process in this suite. */
static rb_status cs_leave(rb_handle_scope *scope, rb_handle self, uint32_t argc, const rb_handle *args, rb_handle *out, void *ctx) {
    rb_state *s=scope->state; rb_fiber *f=s->current; ct_tracker *t=ctx; size_t moves=t->moves;
    static const char text[]="return *['escaped']"; (void)self; CT_CHECK(argc==1);
    CT_CHECK(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK && t->moves==moves+3);
    CT_CHECK(rb_eval(scope,text,sizeof(text)-1,args,out)==RB_TRANSFER && f->transfer.kind==RB_X_RETURN);
    rb_collect(s); ct_string(ct_array(f->transfer.value,1)->items[0],"escaped");
    memset(out,0,sizeof(*out)); return RB_OK; /* The pending nonlocal return must win. */
}
static void cs_cases(void) {
    static const char *const cases[]={
        "a=[]; b=-> {return *a}.call; b<<3; [a,b,-> {next *nil,*[]}.call]==[[],[3],[]]",
        "a=[[1]]; r=while true; break *a,(a[0]<<2;a[0]=4;3),*a; end; [r,a]==[[[1,2],3,4],[4]]",
        "class CsCopy<Hash; private; def to_a(); self[:t]<<1; self[:a]; end; end; t=[]; a=[2]; o=CsCopy.new; o[:a]=a; o[:t]=t; "
            "r=proc {next 0,*o,(a.pop;3),*o}.call; [r,a,t]==[[0,2,3],[],[1,1]]",
        "def cs_with(); yield(1); end; def cs_return(); cs_with {return 0,*[1],2}; 8; end; "
            "[cs_return,cs_with {|n| break *[n]},cs_with {|n| next *nil,n}]==[[0,1,2],[1],[1]]",
        "class CsEach; def each(); [yield(2),yield(4)]; end; end; r=for x in CsEach.new; next *[x],x+1; end; [r,x]==[[[2,3],[4,5]],4]",
        "t=[]; i=0; v=while (i=i+1)<3; next *(t<<i;nil),(t<<i+2;0); end; [t,v]==[[1,3,2,4],nil]",
        "t=[]; x=(break *(t<<1;[1]) until true); y=(begin; break *(t<<2;[2]); end while false); [x,y,t]==[nil,[2],[2]]",
        "def cs_eval(a); binding.eval('return *a,3'); 9; end; cs_eval([1,2])==[1,2,3]",
        "class CsAbsent; def method_missing(n); super; end; end; o=CsAbsent.new; begin; raise('old'); rescue=>e; "
            "v=-> {next *o}.call; [v[0]==o,$!==e]==[true,true]; end",
        "class CsClaim; def respond_to_missing?(s,h); s==:to_a && h; end; def method_missing(n); super; end; end; t=[]; "
            "begin; proc {begin; next (t<<1;0),*CsClaim.new,(t<<2;0); ensure; t<<3; end}.call; false; rescue NoMethodError; t==[1,3]; end",
        "class CsWrong; private; def to_a(); 2; end; end; t=[]; begin; proc {break *CsWrong.new,(t<<1;3)}.call; false; rescue TypeError; t.empty?; end",
        "class CsHidden; def respond_to?(n); false; end; private; def to_a(); raise('unreachable'); end; end; o=CsHidden.new; -> {next *o}.call==[o]",
        "class CsLate; def respond_to_missing?(s,h); def self.to_a(); [2]; end; true; end; def method_missing(n); [1]; end; end; "
            "o=CsLate.new; -> {break *o,*o}.call==[1,2]",
        "class CsProducer; def each(); return *[1],yield(2); end; end; e=CsProducer.new.to_enum; a=e.next; e.feed(3); "
            "begin; e.next; false; rescue StopIteration=>s; a==2 && s.result==[1,3]; end",
        "h={a:1,b:[2]}; h.delete(:a); def h.each(); raise('each'); end; a=-> {return *h}.call; a[0][1]<<3; a[0][0]=4; [a,h]==[[[4,[2,3]]],{b:[2,3]}]",
        "nil.class==NilClass && false.class==FalseClass && true.class==TrueClass && NilClass.name=='NilClass'",
        "class FalseClass; private; def to_a(); [2]; end; end; class TrueClass; private; def method_missing(n); [3]; end; end; -> {return *false,*true}.call==[2,3]",
        "def cs_sup(*x); x; end; class CsBase; def f(*r); r; end; end; class CsSub<CsBase; def f(*r); r=nil; super; end; end; "
            "class NilClass; def to_a(); [4]; end; end; [-> {return *nil}.call,cs_sup(*nil),CsSub.new.f]==[[4],[4],[4]]",
        "class NilClass; undef to_a; end; [-> {next *nil}.call,cs_sup(*nil),CsSub.new.f]==[[nil],[nil],[nil]]"
    };
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_handle b,park,h; ct_native_context native={0};
    char wide[2400]; size_t used; unsigned i; rb_array *a;
    for (i=0;i<CT_COUNT(cases);++i) lp_true(&scope,cases[i],NULL);
    CT_CHECK(rb_define_native(s,"cv_bridge",cv_bridge,&t)==RB_OK);
    lp_true(&scope,"class CsNative; private; def to_a(); x=['kept']; cv_bridge(binding); x; end; end; "
        "p=['prefix']; -> {break *p,*CsNative.new,p}.call==['prefix','changed',['prefix']]",NULL);
    CT_CHECK(rb_define_native(s,"cs_exit",ct_native_break,&native)==RB_OK);
    native.ignore=1; lp_true(&scope,"a=['native kept']; cs_exit {break *a}==a",NULL); CT_CHECK(native.calls==1);
    CT_CHECK(rb_define_native(s,"cs_leave",cs_leave,&t)==RB_OK);
    lp_true(&scope,"class CsJump<Hash; undef to_a; def method_missing(n); cs_leave(self[:home]); end; end; "
        "def cs_outer(t); o=CsJump.new; o[:home]=binding; begin; return *[1],*o,(t<<:bad;2); ensure; t<<:clean; end; end; "
        "t=[]; [cs_outer(t),t]==[['escaped'],[:clean]]",NULL);
    b=ct_eval(&scope,"class CsPark; def respond_to_missing?(n,p); Fiber.yield(:claim); end; private; def method_missing(n); "
        "x=['hook']; Fiber.yield(binding); x; end; end; a=['saved']; f=Fiber.new {begin; while true; break *a,*CsPark.new,*a; end; "
        "ensure; Fiber.yield(:cleanup); end}; binding",NULL);
    lp_true(&scope,"f.resume==:claim",&b); rb_collect(s); park=ct_eval(&scope,"f.resume(true)",&b);
    (void)ct_eval(&scope,"x=['resumed']",&park); (void)ct_eval(&scope,"a[0]='later'",&b); rb_collect(s);
    lp_true(&scope,"f.resume==:cleanup",&b); rb_collect(s); rb_collect(s);
    lp_true(&scope,"f.resume==['saved','resumed','later'] && f.alive?==false",&b);
    used=(size_t)snprintf(wide,sizeof(wide),"def cs_wide(); return ");
    for (i=0;i<257;++i) {
        int n=snprintf(wide+used,sizeof(wide)-used,i==180 || i==255 ? ",*[%u]" : i ? ",%u" : "%u",i);
        CT_CHECK(n>0 && (size_t)n<sizeof(wide)-used); used+=(size_t)n;
    }
    { static const char end[]="; end; cs_wide"; CT_CHECK(sizeof(end)<=sizeof(wide)-used); memcpy(wide+used,end,sizeof(end)); }
    h=ct_eval(&scope,wide,NULL); rb_collect(s); a=ct_array(ct_value(&scope,h),257); for (i=0;i<257;++i) ct_number(a->items[i],i);
    /* Supply a real frozen subclass Array directly: general Array.new and
     * Object#freeze are outside this frontend/library slice. */
    b=ct_eval(&scope,"class CsSubArray<Array; def to_a(); raise('convert'); end; end; a=[1]; binding",NULL);
    h=ct_eval(&scope,"a",&b); a=ct_array(ct_value(&scope,h),1);
    { rb_class *klass=(rb_class *)rb_header_of(ct_value(&scope,ct_eval(&scope,"CsSubArray",&b)));
      rb_gc_link(s,&a->h,&klass->h); a->h.klass=klass; a->h.flags|=RB_OBJ_FROZEN; }
    lp_true(&scope,"r=-> {return *a}.call; r<<2; r.class==Array && r.frozen?==false && a.frozen? && a==[1] && r==[1,2]",&b);
    h=ct_eval(&scope,"a=[2,3]; class Array; def <<(x); raise('append'); end; def [](x); raise('index'); end; def to_a(); raise('convert'); end; "
        "def []=(i,v); raise('store'); end; def self.new(); raise('new'); end; end; -> {next 1,*a,4}.call",NULL);
    a=ct_array(ct_value(&scope,h),4); for (i=0;i<4;++i) ct_number(a->items[i],i+1);
    ct_close(&t,&scope);
}

/* Enumerate allocations in a real call: the partial result grows, a missing
 * hook converts, a Hash yields fresh pairs, and a nil result wraps its input.
 * The already-entered ensure has pre-sized storage even under persistent OOM. */
static size_t cs_fault(size_t point,int persistent) {
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_handle subject,log,out;
    rb_status status; rb_array *a; size_t start,calls;
    subject=ct_eval(&scope,"class CsFault<Hash; def pack(t); begin; t[0]=1; return 0,*self[:seq],*self[:obj],*{k:8},*self[:wrap],9; "
        "ensure; t[1]=1; end; end; end; class CsDynamic; def respond_to_missing?(n,p); true; end; def method_missing(n); [6,7]; end; end; "
        "class CsWrap; def to_a(); nil; end; end; o=CsFault.new; o[:seq]=[1,2,3,4,5]; o[:obj]=CsDynamic.new; o[:wrap]=CsWrap.new; o",NULL);
    log=ct_eval(&scope,"[0,0]",NULL); a=ct_array(ct_value(&scope,log),2);
    CT_CHECK(rb_stack_reserve(s,512,32,16)==RB_OK); rb_collect(s); start=t.calls;
    if (point) {t.fail_at=start+point; t.persistent=persistent;}
    status=rb_call(&scope,subject,"pack",1,&log,&out); calls=t.calls-start;
    if (point) {
        CT_CHECK(status==RB_OOM && s->pending_error==s->core[RB_CORE_OOM]); ct_idle(s);
        CT_CHECK(a->items[0]==a->items[1]); t.no_positive=1; rb_collect(s); rb_collect(s); t.no_positive=0; t.fail_at=0;
        status=rb_call(&scope,subject,"pack",1,&log,&out);
    }
    CT_CHECK(status==RB_OK && a->items[0]==rb_fixnum(1) && a->items[1]==rb_fixnum(1));
    a=ct_array(ct_value(&scope,out),11); ct_number(a->items[0],0); ct_number(a->items[7],7);
    ct_number(ct_array(a->items[8],2)->items[1],8); CT_CHECK(rb_type(a->items[9],RB_T_OBJECT)); ct_number(a->items[10],9);
    ct_close(&t,&scope); return calls;
}
static void cs_tests(void) {
    size_t i,n; cs_cases(); n=cs_fault(0,0); CT_CHECK(n>0);
    for (i=1;i<=n;++i) { (void)cs_fault(i,0); (void)cs_fault(i,1); }
    printf("Control splats: copy boundaries, checked conversions, retained/native transfers and %zu execution denial checks passed\n",2*n);
}
