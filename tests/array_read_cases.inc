/* Ruby 3.4.1 scalar reads: the Array may change while discovering or calling
 * a conversion hook. Reading itself cannot change any storage metadata. */
static size_t read_fault(size_t point,int once) {
    g2_tracker t={0}; rb_handle_scope scope; rb_state *s=g2_open(&t,&scope);
    rb_handle array=g2_eval(&scope,"['kept']",NULL),out,key=g2_eval(&scope,
        "class ReadFault; def respond_to_missing?(n,p); n==:to_int; end; def method_missing(n); [-1][0]; end; end; ReadFault.new",NULL);
    rb_array *a=(rb_array *)rb_header_of(g2_value(&scope,array)); rb_value *items=a->items,first=items[0];
    uint32_t cap=a->capacity; uint64_t serial=a->mutation; size_t start,count; rb_status status;
    rb_collect(s); start=t.calls; if (point) { t.deny=start+point; t.once=once; }
    status=rb_call(&scope,array,"[]",1,&key,&out); count=t.calls-start; t.deny=0;
    if (point) {
        G2(status==RB_OOM && !s->current->frame_count && !s->current->value_count && !s->current->cont_count);
        G2(a->items==items && a->length==1 && a->capacity==cap && a->mutation==serial && items[0]==first);
        rb_collect(s); status=rb_call(&scope,array,"[]",1,&key,&out);
    }
    G2(status==RB_OK && g2_value(&scope,out)==first && a->items==items && a->length==1 && a->capacity==cap && a->mutation==serial);
    g2_close(&t,&scope); return count;
}
static void g2_array_reads(void) {
    static const char *const cases[]={
        "a=store_freeze([7,8]); [a[0],a[-1],a[-2],a[-3],a[2],a[-1.9],a[1.9]]==[7,8,7,nil,nil,8,8]",
        "class RdTrace<Hash; def initialize(x); self[:x]=x; end; end; class RdEnds<RdTrace; def b(); self[:x]<<1; nil; end; alias_method(:begin,:b); "
          "def e(); self[:x]<<2; 8; end; alias_method(:end,:e); private; def to_int(); self[:x]<<3; g2_checkpoint; -1; end; end; "
          "a=store_freeze([1,2]); t=[]; a[RdEnds.new(t)]==2 && t==[1,2,3]",
        "class RdDeny<RdTrace; def respond_to?(n,p); self[:x]<<[n,p]; false; end; def to_int(); raise('unreachable'); end; end; "
          "t=[]; begin; [7][RdDeny.new(t)]; false; rescue TypeError; t==[[:begin,true],[:to_int,true]]; end",
        "class RdSpec<RdTrace; def method_missing(n); self[:x]<<n; if n==:begin; super; else; 0; end; end; end; "
          "t=[]; begin; raise('outer'); rescue=>e; [7][RdSpec.new(t)]==7 && $!==e && t==[:begin,:to_int]; end",
        "class RdClaim<RdTrace; def respond_to_missing?(n,p); self[:x]<<[n,p]; n==:to_int; end; def method_missing(n); self[:x]<<n; super; end; end; "
          "t=[]; begin; [7][RdClaim.new(t)]; false; rescue NoMethodError; t==[[:begin,true],[:to_int,true],:to_int]; end",
        "class RdDirect<RdTrace; def to_int(); raise(self[:x]); end; end; e=NoMethodError.new('conversion'); begin; [7][RdDirect.new(e)]; false; rescue NoMethodError=>got; got==e; end",
        "class RdShrink<RdTrace; def to_int(); self[:x].pop; -1; end; end; a=[7]; a[RdShrink.new(a)]==nil && a.empty?",
        "class RdBad; def to_int(); 0.0; end; end; begin; [1][RdBad.new]; false; rescue TypeError; true; end",
        "a=[1]; def a.[](x); x; end; a[6]==6",
        "class Float; def to_int(); raise('not an implicit send'); end; end; [3,4][1.8]==4"
    };
    g2_tracker t={0}; rb_handle_scope scope; rb_state *s=g2_open(&t,&scope); rb_handle binding; size_t i,count;
    G2(rb_define_native(s,"store_freeze",store_freeze,NULL)==RB_OK && rb_define_native(s,"g2_checkpoint",g2_checkpoint,NULL)==RB_OK);
    for (i=0;i<sizeof(cases)/sizeof(*cases);++i) G2(g2_value(&scope,g2_eval(&scope,cases[i],NULL))==RB_TRUE);
    g2_error(&scope,"[][18446744073709551615]",RB_CORE_RANGE_ERROR);
    g2_error(&scope,"[][0.0/0.0]",RB_CORE_RANGE_ERROR); g2_error(&scope,"[][1.0/0.0]",RB_CORE_RANGE_ERROR);
    g2_error(&scope,"[][nil]",RB_CORE_TYPE_ERROR); g2_error(&scope,"[][false]",RB_CORE_TYPE_ERROR);
    binding=g2_eval(&scope,"class RdPark; def to_int(); Fiber.yield(:int); g2_checkpoint; -1; end; end; a=[1]; f=Fiber.new {a[RdPark.new]}; binding",NULL);
    G2(g2_value(&scope,g2_eval(&scope,"f.resume==:int",&binding))==RB_TRUE);
    (void)g2_eval(&scope,"a[513]='later'",&binding); rb_collect(s); rb_collect(s); g2_text(&scope,g2_eval(&scope,"f.resume",&binding),"later",5);
    if (LONG_MAX==2147483647L) {
        G2(g2_value(&scope,g2_eval(&scope,"a=[1]; a[-2147483648.75]==nil && a[2147483647]==nil",NULL))==RB_TRUE);
        g2_error(&scope,"[][2147483648]",RB_CORE_RANGE_ERROR); g2_error(&scope,"[][-2147483649]",RB_CORE_RANGE_ERROR);
        (void)g2_eval(&scope,"class Integer; def b(); raise('probe'); end; alias_method(:begin,:b); end",NULL);
        G2(g2_value(&scope,g2_eval(&scope,"a=[1]; a[1073741823]==nil && a[-1073741824]==nil",NULL))==RB_TRUE);
        g2_error(&scope,"[][1073741824]",RB_CORE_RUNTIME_ERROR); g2_error(&scope,"[][-1073741825]",RB_CORE_RUNTIME_ERROR);
    }
    g2_close(&t,&scope); count=read_fault(0,0); G2(count);
    for (i=1;i<=count;++i) { (void)read_fault(i,1); (void)read_fault(i,0); }
    printf("Scalar Array read: checked live bounds, missing hooks, exception identity, retained conversion and %zu denial checks passed\n",2*count);
}
