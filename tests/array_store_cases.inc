static void store_expect(rb_handle_scope *scope, const char *source, const rb_handle *binding) {
    if (g2_value(scope,g2_eval(scope,source,binding))!=RB_TRUE) { fprintf(stderr,"Array store expectation: %s\n",source); G2(0); }
}
/* Only the fixture can freeze an Array until the general freeze API exists. */
static rb_status store_freeze(rb_handle_scope *scope, rb_handle self, uint32_t argc,
                              const rb_handle *args, rb_handle *out, void *context) {
    rb_value v; (void)self; (void)context; G2(argc==1); v=g2_value(scope,args[0]);
    G2(rb_type(v,RB_T_ARRAY)); rb_header_of(v)->flags|=RB_OBJ_FROZEN; *out=args[0]; return RB_OK;
}
static size_t store_fault(size_t point, int once) {
    g2_tracker t={0}; rb_handle_scope scope; rb_state *s=g2_open(&t,&scope); rb_handle args[2],array,out;
    rb_array *a; rb_value *old; uint32_t cap; uint64_t serial; size_t start,count; rb_status status;
    array=g2_eval(&scope,"[17]",NULL);
    args[0]=g2_eval(&scope,"class StoreFault; def respond_to_missing?(name,hidden); name==:to_int; end; "
        "def method_missing(name); 513; end; end; StoreFault.new",NULL);
    args[1]=g2_root(&scope,rb_string_new(s,"rooted",6)); a=(rb_array *)rb_header_of(g2_value(&scope,array));
    old=a->items; cap=a->capacity; serial=a->mutation; rb_collect(s); start=t.calls;
    if (point) { t.deny=start+point; t.once=once; }
    status=rb_call(&scope,array,"[]=",2,args,&out); count=t.calls-start; t.deny=0;
    if (point) {
        G2(status==RB_OOM && a->items==old && a->capacity==cap && a->length==1 && a->mutation==serial && a->items[0]==rb_fixnum(17));
        G2(!s->current->frame_count && !s->current->cont_count && !s->current->value_count && s->current->handled_exception==RB_NIL);
        rb_collect(s); G2(rb_call(&scope,array,"[]=",2,args,&out)==RB_OK);
    } else G2(status==RB_OK);
    G2(a->length==514 && a->mutation==serial+1 && a->items[0]==rb_fixnum(17));
    for (uint32_t i=1;i<513;++i) G2(a->items[i]==RB_NIL);
    G2(a->items[513]==g2_value(&scope,args[1]) && a->items[513]==g2_value(&scope,out));
    g2_close(&t,&scope); return count;
}
static void store_publication(rb_handle_scope *scope) {
    rb_state *s=scope->state; rb_fiber *f=s->current; rb_handle h=g2_eval(scope,"[7]",NULL);
    rb_array *a=(rb_array *)rb_header_of(g2_value(scope,h)); uint64_t serial=a->mutation; rb_value rhs,answer;
    G2(rb_stack_reserve(s,32,2,2)==RB_OK); rhs=rb_string_new(s,"only owner",10); G2(rhs!=RB_UNDEF);
    rb_root_store(s,&f->values[0],rb_fixnum(513)); rb_root_store(s,&f->values[1],rhs); f->value_count=2;
    rb_root_store(s,&f->request.receiver,rb_heap_value(a)); rb_root_store(s,&f->request.selector,rb_intern(s,"[]=",3));
    f->request.args_base=0; f->request.argc=2; f->request.destination=RB_NO_INDEX;
    G2(rb_start_call(s)==RB_OK); rb_root_store(s,&f->values[1],RB_NIL);
    G2(rb_vm_step(s)==RB_STEP_DISPATCH && a->capacity>=514 && a->length==1 && a->mutation==serial);
    G2(f->continuations[0].cursor==129 && a->items[128]==RB_NIL); rb_collect(s);
    G2(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK);
    G2(rb_run(s,0,&answer)==RB_OK && answer==rhs); f->value_count=0;
    rb_collect(s); rb_collect(s); G2(a->length==514 && a->mutation==serial+1 && a->items[513]==rhs);
    g2_text(scope,g2_root(scope,a->items[513]),"only owner",10);
}
static void g2_array_stores(void) {
    static const char *const cases[]={
      "a=[7,8]; a[-2]=false; a[a.length]=nil; x=[9]; y=a.send(:[]=,5,x); a[1]=a; y==x && a[1]==a && a[0]==false && a[2]==nil && a[3]==nil && a[4]==nil && a[5]==x && a.length==6",
      "a=[0]; x=begin; a[-2]=8; false; rescue IndexError; true; end; x && a==[0]",
      "a=[]; x=(a[2]=[2,3]); a==[nil,nil,[2,3]] && x==[2,3]",
      "a=[]; begin; a.send(:[]=,0); false; rescue ArgumentError; a.empty?; end",
      "a=[]; a.send(:[]=,0,1,2)==2 && a==[2]",
      "a=[]; begin; a.send(:[]=,0,1,2,3); false; rescue ArgumentError; a.empty?; end",
      "a=[4]; a[1.9]=8; a[-1.9]=42; a==[4,42]",
      "class StState<Hash; def initialize(t); self[:t]=t; end; end; class StOrder<Hash; def pick(t,a); t<<1; a; end; def idx(t); t<<2; self[:t]=t; self; end; def rhs(t); t<<3; 6; end; private; def to_int(); self[:t]<<4; g2_checkpoint; -1; end; end; "
        "k=StOrder.new; a=[0]; t=[]; x=k.pick(t,a)[k.idx(t)]=k.rhs(t); [a,t,x]==[[6],[1,2,3,4],6]",
      "class StEnds<StState; def b(); self[:t]<<1; nil; end; alias_method(:begin,:b); def e(); self[:t]<<2; 0; end; alias_method(:end,:e); def to_int(); self[:t]<<3; 0; end; end; "
        "a=[]; t=[]; a[StEnds.new(t)]=9; [a,t]==[[9],[1,2,3]]",
      "class StDyn<StState; def respond_to_missing?(n,p); self[:t]<<[n,p]; n==:to_int; end; def method_missing(n); self[:t]<<n; -1; end; end; "
        "a=[1]; t=[]; a[StDyn.new(t)]=2; [a,t]==[[2],[[:begin,true],[:to_int,true],:to_int]]",
      "class StDeny<StState; def respond_to?(n); self[:t]<<n; false; end; def to_int(); raise('not reached'); end; end; "
        "a=[0]; t=[]; begin; a[StDeny.new(t)]=9; false; rescue TypeError; [a,t]==[[0],[:begin,:to_int]]; end",
      "class StOpt; def respond_to?(n=nil); true; end; def to_int(); 0; end; end; a=[]; begin; a[StOpt.new]=1; false; rescue ArgumentError; a.empty?; end",
      "class StBoth<StState; def respond_to?(n,p); self[:t]<<[n,p]; n==:to_int; end; def respond_to_missing?(n,p); self[:t]<<[:hook,n,p]; false; end; def method_missing(n); raise('not reached'); end; end; "
        "a=[]; t=[]; begin; a[StBoth.new(t)]=9; false; rescue TypeError; [a,t]==[[],[[:begin,true],[:to_int,true],[:hook,:to_int,true]]]; end",
      "class StArity; def respond_to?(n,p); n==:to_int && p; end; def method_missing(n); 1; end; end; a=[]; a[StArity.new]=4; a==[nil,4]",
      "class StClaimBare; def respond_to_missing?(n,p); true; end; end; a=[]; begin; a[StClaimBare.new]=1; false; rescue TypeError; a.empty?; end",
      "class StSuper<StState; def method_missing(n); self[:t]<<n; super; end; end; t=[]; a=[1]; "
        "begin; raise('outer'); rescue=>outer; x=begin; a[StSuper.new(t)]=9; false; rescue TypeError; true; end; x && $!==outer && t==[:begin,:to_int] && a==[1]; end",
      "class StClaim; def respond_to_missing?(n,p); n==:to_int; end; def method_missing(n); super; end; end; a=[1]; begin; a[StClaim.new]=5; false; rescue NoMethodError; a==[1]; end",
      "class StDirect; def to_int(); raise(NoMethodError.new('direct')); end; end; a=[1]; begin; a[StDirect.new]=5; false; rescue NoMethodError=>e; e.message=='direct' && a==[1]; end",
      "class StBad; def to_int(); 0.0; end; end; a=[1]; begin; a[StBad.new]=5; false; rescue TypeError; a==[1]; end",
      "class StShrink<StState; def to_int(); self[:t].pop; -1; end; end; a=[1]; begin; a[StShrink.new(a)]=5; false; rescue IndexError; a.empty?; end",
      "class StRaise<StState; def to_int(); self[:t]<<7; raise('inside'); end; end; a=[1]; begin; a[StRaise.new(a)]=5; false; rescue RuntimeError=>e; e.message=='inside' && a==[1,7]; end",
      "class StIce<Hash; def initialize(a,v); self[:a]=a; self[:v]=v; end; def to_int(); store_freeze(self[:a]); self[:v]; end; end; a=[1]; begin; a[StIce.new(a,0)]=5; false; rescue FrozenError; a==[1]; end",
      "a=[1]; begin; a[StIce.new(a,-5)]=5; false; rescue IndexError; a==[1]; end",
      "a=[1]; begin; a[StIce.new(a,nil)]=5; false; rescue TypeError; a==[1]; end",
      "a=[1]; store_freeze(a); begin; a[StRaise.new(a)]=5; false; rescue FrozenError; a==[1]; end",
      "class StMaybe<StState; def method_missing(n); self[:t]<<n; if n==:begin; raise(NoMethodError.new('unrelated')); end; 0; end; end; "
        "a=[]; t=[]; a[StMaybe.new(t)]=7; [a,t,$!]==[[7],[:begin,:to_int],nil]",
      "class StSwallow; def method_missing(n); raise('keep'); end; end; a=[]; begin; a[StSwallow.new]=2; false; rescue RuntimeError=>e; e.message=='keep' && a.empty?; end",
      "a=[]; begin; a[nil]=0; false; rescue TypeError; a.empty?; end",
      "class << nil; def to_int(); raise('not reached'); end; end; a=[]; begin; a[nil]=3; false; rescue TypeError; a.empty?; end",
      "a=[]; begin; a[18446744073709551615]=0; false; rescue RangeError; a.empty?; end",
      "a=[]; begin; a[1.0/0.0]=0; false; rescue RangeError; a.empty?; end",
      "a=[]; begin; a[0.0/0.0]=0; false; rescue RangeError; a.empty?; end",
      "class Float; def to_int(); raise('not an implicit send'); end; end; a=[0]; a[-0.75]=1; a==[1]",
      "a=[0]; def a.[]=(i,v); :method; end; (a[0]=:right)==:right && a.send(:[]=,0,1)==:method && a==[0]"
    };
    g2_tracker t={0}; rb_handle_scope scope; rb_state *s=g2_open(&t,&scope); rb_handle binding;
    size_t i,count; G2(rb_define_native(s,"g2_checkpoint",g2_checkpoint,NULL)==RB_OK);
    G2(rb_define_native(s,"store_freeze",store_freeze,NULL)==RB_OK);
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) store_expect(&scope,cases[i],NULL);
    if (LONG_MAX==2147483647L) {
        g2_error(&scope,"a=[]; a[-2147483649]=1",RB_CORE_RANGE_ERROR);
        g2_error(&scope,"a=[]; a[-2147483648.75]=1",RB_CORE_INDEX_ERROR);
        g2_error(&scope,"a=[]; a[StIce.new(a,268435454)]=1",RB_CORE_FROZEN_ERROR);
        g2_error(&scope,"a=[]; a[StIce.new(a,268435455)]=1",RB_CORE_INDEX_ERROR);
    }
    binding=g2_eval(&scope,"class StPark; def to_int(); Fiber.yield(:waiting); g2_checkpoint; -1; end; end; a=[1]; v='root'; f=Fiber.new {a[StPark.new]=v}; binding",NULL);
    store_expect(&scope,"f.resume==:waiting",&binding); (void)g2_eval(&scope,"a[300]=9",&binding); rb_collect(s); rb_collect(s);
    store_expect(&scope,"f.resume==v && a[300]==v && a[299]==nil && a[0]==1 && a.size==301",&binding);
    store_publication(&scope); g2_close(&t,&scope); count=store_fault(0,0); G2(count>0);
    for (i=1;i<=count;++i) { (void)store_fault(i,1); (void)store_fault(i,0); }
    printf("Scalar Array store: checked probes, frozen/error ordering, native relocation, suspended conversion, barriered growth and %zu transient/persistent denial checks passed\n",2*count);
}
