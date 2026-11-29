static void mid_tests(void) {
    static const char edit[]="raise('wrong slots') unless h==o && m==[] && z==nil; old=m; old<<:saved; h=:head; m=:middle; z=:last";
    static const char failed[]="bag.size==1 && bag[0].eval('[h,m,z,old]')==[:head,:middle,:last,[:saved]]";
    static const hr_case cases[]={
        {"o[:source]=[]; proc {|h,*m,z;old| h}",edit,failed,"k=bag.size-1; bag[k].eval('m<<7; [h,m,z,old]')==[nil,[7],nil,[:saved]] && o[:source]==[]"},
        {"o[:source]=[8]; proc {|h,*m,z;old| z}",edit,failed,"k=bag.size-1; bag[k].eval('[h,m,z,old]')==[8,[],nil,[:saved]]"},
        {"o[:source]=[6,8]; proc {|h,*m,z;old| m}",edit,failed,"k=bag.size-1; bag[k].eval('[h,m,z,old]')==[6,[],8,[:saved]]"},
        {"src<<11; proc {|h,*m,z;old| z}",edit,failed,"k=bag.size-1; bag[k].eval('m<<0; [h,m,z,old]')==[1,[2,3,4,5,6,7,8,9,10,0],11,[:saved]] && src.size==11"},
        {"o[:source]=nil; proc {|h,*m,z;old| m}",edit,failed,failed}};
    static const char *const excluded[]={"proc {|h,*m,y,z,**k| h}","proc {|h,*m,z,k:| h}","proc {|a=1,*m,z| m}",
        "proc {|h,*m,z,&b| z}","->(h,*m,z){h}"};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,park; unsigned calls=0; size_t i,k,n,total=0;
    rp_entry(&scope,&t,1);
    for(i=0;i<sizeof(excluded)/sizeof(excluded[0]);++i){rb_handle h=ar_eval(&scope,excluded[i],NULL);
        AR(!(((rb_proc *)rb_header_of(ar_value(&scope,h)))->code->flags & C_DECOMPOSE));}
    ar_true(&scope,"o={}; def o.to_ary(); [7]; end; p=proc {|h,*m,z| [h,m,z]}; p.call(o)==[7,[],nil] && "
        "p.call(o,**{})==[o,[],nil] && p.call([1,2],**nil)==[[1,2],[],nil] && p.call(o,k:2)==[o,[],{k:2}] && "
        "begin; lambda {|h,*m,z| h}.call(o); false; rescue ArgumentError; true; end",NULL);
    b=ar_eval(&scope,"class MidPark; def to_ary(); a=[3]; Fiber.yield(binding); a; end; end; "
        "f=Fiber.new do |_x,*m,_x;seen| if seen==nil; seen=proc {_x}; Fiber.yield(binding); redo; end; seen.call+m[0]+binding.eval('_x'); end; binding",NULL);
    park=ar_eval(&scope,"f.resume(MidPark.new)",&b); ar_collect(s,&t); ar_true(&scope,"a=[30,8,9]; true",&park);
    park=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_true(&scope,"_x==9 && m==[8] && (_x=4)==4",&park); ar_number(&scope,"f.resume",&b,42);
    AR(rb_define_native(s,"mid_leave",tc_native,&calls)==RB_OK);
    ar_true(&scope,"class MidExit<Hash; def to_ary(); begin; mid_leave(self[:home]); ensure; self[:t]<<:hook; end; end; end; "
        "def mid_home(o,t); o[:home]=binding; p=proc do |h,*m,z| t<<:body; ensure; t<<:inner; end; begin; p.call(o); ensure; t<<:outer; end; 0; end; "
        "t=[]; o=MidExit.new; o[:t]=t; [mid_home(o,t),t]==[42,[:hook,:outer]]",NULL);
    AR(calls==1); ar_close(&t,&scope);
    for(k=0;k<sizeof(cases)/sizeof(cases[0]);++k){n=hr_fault(&cases[k],0,0); if(k==4){AR(!n); continue;} AR(n>=(k==3 ? 4u : 1u));
        for(i=1;i<=n;++i){(void)hr_fault(&cases[k],i,0); (void)hr_fault(&cases[k],i,1);} total+=2*n;}
    printf("Head/rest/post blocks: short input priority, closed endpoints and %zu middle allocation denial checks passed\n",total);
}
