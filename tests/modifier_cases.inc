/* Independent Ruby 3.4.1 outcomes; no reference interpreter in the build. */
static void modifier_cases(rb_handle_scope *scope) {
    static const char *const cases[]={
        "i=0; t=[]; a=(t<<i while (i=i+1)<3); b=(i=i+1 until i>=5); [a,b,i,t]==[nil,nil,5,[1,2]]",
        "x=42 while x; def md_late(); 37; end; t=[]; t<<md_late while (md_late=t.empty?); [x,t,md_late]==[nil,[37],false]",
        "i=0; b=binding; [b.eval('z=i while false; z'),b.eval('z')]==[nil,nil]",
        "i=0; x=(begin; i=1; end) while false; (begin; i=1; end) while false; begin; i=2; end+1 while false; [x,i]==[nil,0]",
        "t=[]; c=0; r=(t<<8 while begin; c=c+1; t<<c; if c==1; next; end; if c==2; redo; end; break 42; true; end); [r,t]==[42,[1,2,8,3]]",
        "i=0; c=0; r=(if (i=i+1)==1; redo; else; break 42; end until (c=c+1)>=3); [r,c,i]==[42,1,2]",
        "t=[]; i=0; x=(next(t<<i) while (i=i+1)<3); [x,i,t,(break while true)]==[nil,3,[1,2],nil]",
        "i=0; j=0; t=[]; break(t<<i) while (i=i+1)<3 while (j=j+1)<3; [i,j,t]==[2,3,[1,2]]",
        "i=0; j=0; t=[]; t<<i while (i=i+1)<2 until (j=j+1)>2; [i,j,t]==[3,3,[1]]",
        "i=0; t=[]; while i<3; i=i+1; t<<(break i while true); end; t==[1,2,3]",
        "i=0; t=[]; r=([1].each {break (i=i+1)} while (t<<i).size<3); [r,i,t]==[nil,2,[0,1,2]]",
        "proc {break 42 while true; 7}.call==7 && -> {next 42 until true; 8}.call==8",
        "def md_y(t); yield while t.empty?; :tail; end; t=[]; md_y(t){t<<1; break 42}==42 && t==[1]",
        "def md_ret(t); return(t<<1) while t.empty?; :tail; end; def md_empty(); return while true; 9; end; [md_ret([]),md_empty]==[[1],nil]",
        "def md_pred(); yield; end; i=0; i=i+1 while md_pred do; i<2; end; i==2",
        "i=0; i=i+1 while\ni<2; i=i+1\nwhile false; end; i==3",
        "def md_wrap(x); x; end; md_wrap((break 42 while true))==42 && [(break 7 until false)]==[7]",
        "i=0; ((i=i+1; break 42 while true))==42 && i==1",
        "t=[]; old=RuntimeError.new('old'); i=0; r=(if true; begin; raise(old); rescue=>e; t<<e; i=i+1; next; ensure; t<<$!; end; end while i<2); [r,t,$!]==[nil,[old,nil,old,nil],nil]",
        "i=0; begin; i=i+1; raise('again'); rescue; retry while i<2; end; i==2 && $!==nil",
        "i=0; j=0; x=(if true; begin; i=i+1; if i==1; raise('first'); end; break i; rescue; retry; ensure; j=j+1; end; end while true); [x,i,j,$!]==[2,2,1,nil]",
        "t=[]; i=0; (begin; i=i+1; if i==1; next; end; break 42; ensure; t<<i; end) while true; t==[1,2]",
        "i=0; r=(i=i+1 while begin; raise('x'); rescue; i<2; end); [r,i,$!]==[nil,2,nil]",
        "i=0; t=[]; v=(while i<2; i=i+1; begin; break i; ensure; t<<i; end; end while i<2); [v,t]==[nil,[1,2]]",
        "c=0; i=0; t=[]; t<<i while (break (i=i+1) while (c=c+1)<3); [t,c,i]==[[1,2],3,2]",
        "xs=[]; j=0; while j<2; xs<<(break 42 while j==0); j=j+1; end; xs==[42,nil]",
        "def md_skip(); 8; end; def md_skip(); 0; end while false; md_skip==8",
        "i=0; t=[]; r=(t<<1 while begin; i=i+1; begin; if i==1; next; end; i<3; ensure; t<<i; end; end); [r,t]==[nil,[1,2,1,3]]",
        "def md_origin(t); i=0; v=(if true; i=i+1; begin; return 7; ensure; next; end; end while i<1); t<<9; v; end; t=[]; [md_origin(t),t]==[nil,[9]]",
        "def md_arrive(t); i=0; v=(if true; i=i+1; begin; proc {return 7}.call; ensure; next; end; end while i<1); t<<9; v; end; t=[]; [md_arrive(t),t]==[7,[]]",
        "def md_resc(t); i=0; v=(if true; i=i+1; begin; raise('old'); rescue; return 7; ensure; next; end; end while i<1); t<<9; v; end; t=[]; [md_resc(t),t]==[7,[]]",
        "def md_eval(t); i=0; v=(if true; i=i+1; begin; binding.eval('return 7'); ensure; break 3; end; end while i<1); t<<9; v; end; t=[]; [md_eval(t),t]==[3,[9]]",
        "old=RuntimeError.new('old'); i=0; x=begin; (if true; i=i+1; begin; raise(old); ensure; next; end; end while i<1); 3; rescue=>e; e==old; end; [x,i,$!]==[true,1,nil]",
        "def md_native(); (begin; break ['heap'+' value']; ensure; lp_bridge; end) while true; end; md_native==['heap value']"
    };
    uint32_t i; rb_handle graph,park;
    static const char prefix[]="def md_wide(t); x=(if true; begin; ", item[]="t<<1;";
    static const char tail[]="break 42; ensure; t<<2; end; end while begin; t.empty?; end); late=3; x; end; t=[]; md_wide(t)==42 && t.length==81 && t[-1]==2";
    char text[sizeof(prefix)-1+80*(sizeof(item)-1)+sizeof(tail)],*at=text;
    for (i=0;i<CT_COUNT(cases);++i) lp_true(scope,cases[i],NULL);
    ct_error(scope,"t=[]; begin; raise('old'); ensure; t<<(break 7 while true); end",NULL,RB_CORE_RUNTIME_ERROR);
    lp_true(scope,"begin; eval('break') while true; false; rescue SyntaxError; true; end",NULL);
    graph=ct_eval(scope,"t=[]; i=0; f=Fiber.new {x=(if true; begin; break ['heap'+' value']; ensure; t<<Fiber.yield(binding); end; end while (i=i+1)<3); [x,i,t]}; binding",NULL);
    park=ct_eval(scope,"f.resume",&graph); rb_collect(scope->state); rb_collect(scope->state);
    lp_true(scope,"i==1",&park); lp_true(scope,"f.resume(9)==[['heap value'],1,[9]] && f.alive?==false",&graph);
    /* Cross the 8-bit logical-PC boundary with internal conditionals, a body
     * exception region, and a trailing method local that relocates registers. */
    memcpy(at,prefix,sizeof(prefix)-1); at+=sizeof(prefix)-1;
    for (i=0;i<80;++i) { memcpy(at,item,sizeof(item)-1); at+=sizeof(item)-1; }
    memcpy(at,tail,sizeof(tail));
    lp_true(scope,text,NULL);
    puts("Modifier loops: lexical classification, nested targets, origin-sensitive ensures, native relocation and suspended results passed");
}
