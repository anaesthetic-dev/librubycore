/* On a late **, even earlier call-keyword stores acquire the 128-pair
 * boundaries of a literal. A premature hash callback can exit the whole list. */
static void ch_wide(rb_handle_scope *scope) {
    char text[8192]; unsigned i,mode;
    static const char *const heads[]={"break 0,", "break ch_kw(", "break ch_kw("};
    static const char *const tails[]={"", ")", ",**{})"};
    for (mode=0;mode<3;++mode) {
        size_t at=(size_t)snprintf(text,sizeof(text),"def ch_kw(**k); [0,k]; end; def ch_w(k,t); begin; %s",heads[mode]);
        for (i=0;i<260;++i) {
            char key[16]="k"; int n;
            if (i%128) (void)snprintf(key,sizeof(key),"%u",i);
            n=snprintf(text+at,sizeof(text)-at,"%s=>(t[0]=%u),",key,i);
            CT_CHECK(n>0 && (size_t)n<sizeof(text)-at); at+=(size_t)n;
        }
        { int n=snprintf(text+at-1,sizeof(text)-at+1,"%s; end while false; end; t=[0,[],false]; k=[t]; "
            "def k.hash(); t=self[0]; t[1]<<t[0]; if t[2]; raise('stop'); end; 3; end; r=ch_w(k,t); t[2]=true; "
            "begin; ch_w(k,t); false; rescue RuntimeError=>e; e.message=='stop' && r[1].size==258 && t[1]==%s; end",
            tails[mode],mode==1 ? "[259,259,259,259]" : "[127,255,259,127]"); CT_CHECK(n>0 && (size_t)n<sizeof(text)-at+1); }
        lp_true(scope,text,NULL);
    }
}
static void ch_cases(void) {
    static const char *const cases[]={
        "h={}; [-> {next **h}.call,while true; break 1,**h; end,-> {return 1,{**h}}.call,-> {next *[],**nil}.call]==[{},[1],[1,{}],[]]",
        "x=42; h={v:[1]}; def ch_home(x,h); return :a=>x,**h,x:; end; r=ch_home(x,h); r[:v]<<2; r[:z]=4; "
            "r.keys==[:a,:v,:x,:z] && r.values==[42,[1,2],42,4] && h=={v:[1,2]}",
        "class ChSub<Hash; def to_hash(); raise('to_hash'); end; def each(); raise('each'); end; end; h=ChSub.new(9).compare_by_identity; "
            "h[:r]=1; r=-> {return **h}.call; r[:z]=2; [r.class==Hash,r.default,r.compare_by_identity?,r.values,h.values]==[true,nil,false,[1,2],[1]]",
        "class ChConst; end; def ch_v(); 4; end; r=-> {return 0, ChConst:,ch_v:,\"with space\":3}.call; r[1].values==[ChConst,4,3]",
        "t=[]; k=proc {|x| t<<x; :dup}; v=proc {|x| t<<x; x}; r=-> {break 0,k.call(1)=>v.call(2),k.call(3)=>v.call(4),**(t<<5;{}),z:v.call(6)}.call; "
            "[r,t]==[[0,{dup:4,z:6}],[1,2,3,4,5,6]]",
        "class ChEnum; def each(); return 0, **yield(2); end; end; e=ChEnum.new.to_enum; x=e.next; e.feed({a:x}); "
            "begin; e.next; false; rescue StopIteration=>err; err.result==[0,{a:2}]; end",
        "def ch_bound(x); [1].each {binding.eval('return x, x:')}; 9; end; ch_bound(3)==[3,{x:3}]",
        "o=[]; def o.method_missing(n); super; end; begin; raise('outer'); rescue=>old; x=begin; -> {next **o}.call; false; "
            "rescue TypeError=>e; e.cause==old; end; x && $!==old; end",
        "err=NoMethodError.new('claimed'); o=[err]; def o.respond_to_missing?(n,p); n==:to_hash && p; end; "
            "def o.method_missing(n); raise(self[0]); end; t=[]; begin; -> {begin; return 0,**o,x:(t<<1); ensure; t<<2; end}.call; "
            "false; rescue NoMethodError=>e; e==err && t==[2]; end",
        "class ChSuper; def ch_f(**k); k; end; end; class ChSuperChild<ChSuper; def ch_f(**k); k=[]; def k.method_missing(n); "
            "{x:42}; end; super; end; end; o=[]; def o.method_missing(n); {x:9}; end; def ch_call(**k); k; end; "
            "[ChSuperChild.new.ch_f,ch_call(**o),{**o}]==[{x:42},{x:9},{x:9}]",
        "class ChK<Hash; def hash(); 7; end; def eql?(other); self[:t]<<other[:n]; self[:match]==other[:n]; end; end; "
            "t=[]; ks=[]; i=0; while i<7; k=ChK.new; k[:n]=i; k[:t]=t; ks<<k; i=i+1; end; h={}; ks.each {|k| h[k]=k[:n]}; "
            "h.delete(ks[0]); h.delete(ks[3]); h.delete(ks[6]); h[ks[0]]=9; h.rehash; q=ChK.new; q[:t]=[]; q[:match]=4; "
            "r=-> {return 0,**h,q=>42}.call[1]; [q[:t],r.values,h.values]==[[1,2,4],[1,2,42,5,9],[1,2,4,5,9]]"
    };
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_handle b,park; unsigned i;
    for (i=0;i<CT_COUNT(cases);++i) lp_true(&scope,cases[i],NULL);
    ch_wide(&scope);
    b=ct_eval(&scope,"a=['old']; h={x:2}; k=[]; def k.hash(); 7; end; src={k=>3,z:4}; def k.hash(); Fiber.yield(:key); 7; end; "
        "o=[src]; class << o; def respond_to_missing?(n,p); Fiber.yield(:claim); end; private; def method_missing(n); "
        "x={}; Fiber.yield(binding); x; end; end; f=Fiber.new {begin; while true; break *a,**h,**o,last:h[:x]; end; "
        "ensure; Fiber.yield(:ensure); end}; binding",NULL);
    lp_true(&scope,"f.resume==:claim",&b); (void)ct_eval(&scope,"a[0]='later'; h[:x]=8",&b); rb_collect(s);
    park=ct_eval(&scope,"f.resume(true)",&b); (void)ct_eval(&scope,"x=self[0]",&park); rb_collect(s);
    lp_true(&scope,"f.resume==:key",&b); lp_true(&scope,"begin; src[:bad]=0; false; rescue RuntimeError; true; end",&b);
    (void)ct_eval(&scope,"src[:z]=7",&b); rb_collect(s); lp_true(&scope,"f.resume==:ensure",&b); rb_collect(s);
    lp_true(&scope,"r=f.resume; src[:new]=9; r[0]=='old' && r[1].values==[2,3,7,8] && f.alive?==false",&b);
    CT_CHECK(rb_define_native(s,"ch_relocate",cv_bridge,&t)==RB_OK);
    lp_true(&scope,"o=[]; def o.to_hash(); x=1; ch_relocate(binding); {k:x}; end; r=while true; break :pre,**o; end; "
        "r==[:pre,{k:['changed']}]",NULL);
    CT_CHECK(rb_define_native(s,"ch_leave",cs_leave,&t)==RB_OK);
    lp_true(&scope,"def ch_outer(t); k=[binding]; def k.hash(); 3; end; h={k=>7}; t[0]=h; def k.hash(); ch_leave(self[0]); end; "
        "begin; return 3, **h,z:(t<<:bad); ensure; t<<:done; end; end; t=[nil]; r=ch_outer(t); t[0][:new]=1; "
        "r==['escaped'] && t.size==2 && t[1]==:done",NULL);
    /* The empty-tail test and literal construction are storage operations. */
    lp_true(&scope,"h={z:1}; class Hash; def empty?(); raise('test'); end; def []=(k,v); raise('store'); end; "
        "def each(); raise('each'); end; def self.new(); raise('new'); end; end; r=-> {return 0,**h,z:42}.call; "
        "r[1].values==[42] && -> {return 0, **nil}.call==[0]",NULL);
    ct_close(&t,&scope);
}

/* Deny during conversion, guarded source traversal, and packed-result growth.
 * A failed call must release the iterator and an entered ensure must finish;
 * the same source and same VM must work after two allocation-free collections. */
static size_t ch_fault(size_t point,int persistent) {
    ct_tracker t={0}; rb_handle_scope scope; rb_state *s=ct_open(&t,&scope); rb_handle b,obj,src,log,out;
    rb_status status; rb_hash *h; rb_array *a,*marks; size_t start,calls;
    b=ct_eval(&scope,"class ChFault<Hash; def pack(t); begin; t[0]=1; return *[0,1,2,3],4=>5,**self[:src],**self[:obj],z:8; "
        "ensure; t[1]=1; end; end; end; k=[]; def k.hash(); [6][0]; end; src={k=>6,b:7}; o=[]; "
        "def o.method_missing(n); {c:3}; end; obj=ChFault.new; obj[:src]=src; obj[:obj]=o; binding",NULL);
    obj=ct_eval(&scope,"obj",&b); src=ct_eval(&scope,"src",&b); log=ct_eval(&scope,"[0,0]",&b);
    h=(rb_hash *)rb_header_of(ct_value(&scope,src)); marks=ct_array(ct_value(&scope,log),2);
    CT_CHECK(rb_stack_reserve(s,512,48,32)==RB_OK); rb_collect(s); start=t.calls;
    if (point) { t.fail_at=start+point; t.persistent=persistent; }
    status=rb_call(&scope,obj,"pack",1,&log,&out); calls=t.calls-start;
    if (point) {
        CT_CHECK(status==RB_OOM && s->pending_error==s->core[RB_CORE_OOM] && !h->iterators); ct_idle(s);
        CT_CHECK(marks->items[0]==marks->items[1]); t.no_positive=1; rb_collect(s); rb_collect(s); t.no_positive=0; t.fail_at=0;
        status=rb_call(&scope,obj,"pack",1,&log,&out);
    }
    CT_CHECK(status==RB_OK && !h->iterators && h->table->live==2);
    CT_CHECK(marks->items[0]==rb_fixnum(1) && marks->items[1]==rb_fixnum(1));
    a=ct_array(ct_value(&scope,out),5); ct_number(a->items[0],0); ct_number(a->items[3],3);
    CT_CHECK(rb_type(a->items[4],RB_T_HASH)); h=(rb_hash *)rb_header_of(a->items[4]); CT_CHECK(h->table->live==5);
    ct_number(h->table->entries[0].value,5); ct_number(h->table->entries[1].value,6); ct_number(h->table->entries[4].value,8);
    ct_close(&t,&scope); return calls;
}
static void ch_tests(void) {
    size_t i,n; ch_cases(); n=ch_fault(0,0); CT_CHECK(n>0);
    for (i=1;i<=n;++i) { (void)ch_fault(i,0); (void)ch_fault(i,1); }
    printf("Control Hash tails: ordered collisions, suspended/native merge and %zu execution denial checks passed\n",2*n);
}
