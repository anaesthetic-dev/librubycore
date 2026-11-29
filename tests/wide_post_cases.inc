/* A complete physical-slot oracle at the compiler limit, across an operand-width change. */
static void wp_limit(rb_handle_scope *scope) {
    char code[4096]="proc {|*r"; size_t k=strlen(code),last; uint32_t i,j; rb_handle p,o,result;
    rb_code *c; rb_parameters params; rb_state *s=scope->state;
    for(i=0;i<127;++i) k+=(size_t)snprintf(code+k,sizeof(code)-k,",z%u",i);
    last=k; for(i=0;i<130;++i) k+=(size_t)snprintf(code+k,sizeof(code)-k,"%ct%u",i ? ',' : ';',i);
    k+=(size_t)snprintf(code+k,sizeof(code)-k,"| [r");
    for(i=0;i<127;++i) k+=(size_t)snprintf(code+k,sizeof(code)-k,",z%u",i);
    AR(k+3<sizeof(code)); memcpy(code+k,"]}",3);
    p=ar_eval(scope,code,NULL); c=((rb_proc *)rb_header_of(ar_value(scope,p)))->code;
    AR(rb_parameters_read(s,c,&params)==RB_OK && params.pre==0 && params.rest==0 && params.post==127);
    AR(rb_code_width(c)==2 && rb_code_word(c,1)==258 && rb_code_word(c,3)==127);
    {uint32_t flags=c->flags; c->flags=flags+1; AR(!rb_decompose_header(c)); c->flags=flags;}
    for(j=0;j<2;++j){uint32_t n=j ? 136 : 3,rest=j ? 9 : 0; rb_array *a,*r;
        o=ar_eval(scope,j ? "o={}; def o.to_ary(); a=[]; i=0; while i<136; a<<i; i=i+1; end; a; end; o" :
            "o={}; def o.to_ary(); [0,1,2]; end; o",NULL);
        AR(rb_call(scope,p,"call",1,&o,&result)==RB_OK && rb_type(ar_value(scope,result),RB_T_ARRAY));
        a=(rb_array *)rb_header_of(ar_value(scope,result)); AR(a->length==128 && rb_type(a->items[0],RB_T_ARRAY));
        r=(rb_array *)rb_header_of(a->items[0]); AR(r->length==rest);
        for(i=0;i<rest;++i){AR(r->items[i]==rb_fixnum(i));}
        for(i=0;i<127;++i){AR(a->items[1+i]==(i+rest<n ? rb_fixnum(i+rest) : RB_NIL));}}
    memcpy(code+last,",extra| nil}",sizeof(",extra| nil}")); AR(rb_eval(scope,code,strlen(code),NULL,&result)==RB_LIMIT);
    ar_number(scope,"40+2",NULL,42);
}
static void wp_tests(void) {
    static const char nocut[]="bag.size==1 && bag[0].eval('[r,x,y,z,old]')==[:r,:x,:y,:z,[:saved]]";
    static const char *const excluded[]={"proc {|*,x,y,z| x}","proc {|a=1,*m,x,y| x}","proc {|*m,x,y,k:| y}",
        "proc {|a,*m,x,y,**nil| x}","proc {|a,b,*m,x,y,&blk| x}","->(a,b,*m,x,y){m}"};
    static const hr_case front={"o[:source]=[5]; proc {|*r,x,y,z;old| x}",
        "raise('receiver') unless x==o && y==nil && z==nil && r==[]; old=r; old<<:saved; r=:r; x=:x; y=:y; z=:z",nocut,
        "k=bag.size-1; bag[k].eval('r<<8; [r,x,y,z,old]')==[[8],5,nil,nil,[:saved]] && o[:source]==[5]"};
    static const char edit[]="raise('receiver') unless a==o && b==nil && r==[] && x==nil && y==nil && z==nil; old=r; old<<:saved; a=:a; b=:b; r=:r; x=:x; y=:y; z=:z";
    static const char fail[]="bag.size==1 && bag[0].eval('[a,b,r,x,y,z,old]')==[:a,:b,:r,:x,:y,:z,[:saved]]";
    static const hr_case cases[]={
        {"o[:source]=[7]; proc {|a,b,*r,x,y,z;old| x}",edit,fail,"k=bag.size-1; bag[k].eval('[a,b,r,x,y,z,old]')==[7,nil,[],nil,nil,nil,[:saved]]"},
        {"o[:source]=[1,2,3,4]; proc {|a,b,*r,x,y,z;old| z}",edit,fail,"k=bag.size-1; bag[k].eval('[a,b,r,x,y,z,old]')==[1,2,[],3,4,nil,[:saved]]"},
        {"src<<11; src<<12; src<<13; src<<14; proc {|a,b,*r,x,y,z;old| r}",edit,fail,"k=bag.size-1; bag[k].eval('r<<0; [a,b,r,x,y,z,old]')==[1,2,[3,4,5,6,7,8,9,10,11,0],12,13,14,[:saved]] && src.size==14"},
        {"o[:source]=nil; proc {|a,b,*r,x,y,z;old| r}",edit,fail,fail}};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle bind,b; size_t i,k,total=0,n; unsigned calls=0;
    wp_limit(&scope); wp_root_entry(&scope,&t,"proc {|*r,x,y,z| x+y}",0,3); wp_root_entry(&scope,&t,"proc {|a,b,*r,x,y| a+b}",2,2);
    for(i=0;i<sizeof(excluded)/sizeof(excluded[0]);++i){rb_handle h=ar_eval(&scope,excluded[i],NULL); AR(!(((rb_proc *)rb_header_of(ar_value(&scope,h)))->code->flags & C_DECOMPOSE));}
    ar_true(&scope,"o={}; def o.to_ary(); [4,5]; end; p=proc {|*r,x,y,z| [r,x,y,z]}; p.call(o)==[[],4,5,nil] && "
        "p.call(o,**nil)==[[],o,nil,nil] && p.call([1,2],**{})==[[],[1,2],nil,nil] && p.call(1,k:2)==[[],1,{k:2},nil]",NULL);
    bind=ar_eval(&scope,"class WpWait; def respond_to_missing?(n,p); Fiber.yield(n); true; end; def method_missing(n); a=[0]; Fiber.yield(binding); a; end; end; "
        "f=Fiber.new do |*r,_x,y,_x;b| if b==nil; b=proc {_x}; Fiber.yield(binding); redo; end; b.call+y+binding.eval('_x'); end; binding",NULL);
    ar_true(&scope,"f.resume(WpWait.new)==:to_ary",&bind); ar_collect(s,&t); b=ar_eval(&scope,"f.resume",&bind); ar_collect(s,&t);
    ar_true(&scope,"a=[30,8]; true",&b); b=ar_eval(&scope,"f.resume",&bind); ar_collect(s,&t); ar_true(&scope,"r==[] && _x==nil && (_x=4)==4",&b); ar_number(&scope,"f.resume",&bind,42);
    AR(rb_define_native(s,"wp_exit",tc_native,&calls)==RB_OK);
    ar_true(&scope,"class WpExit<Hash; def to_ary(); begin; wp_exit(self[:b]); ensure; self[:t]<<:hook; end; end; end; "
        "def wp_home(o,t); o[:b]=binding; p=proc do |a,b,*r,x,y| t<<:body; ensure; t<<:inner; end; begin; p.call(o); ensure; t<<:outer; end; end; "
        "t=[]; o=WpExit.new; o[:t]=t; [wp_home(o,t),t]==[42,[:hook,:outer]]",NULL); AR(calls==1); ar_close(&t,&scope);
    for(k=0;k<=sizeof(cases)/sizeof(cases[0]);++k){const hr_case *test=k ? &cases[k-1] : &front; n=hr_fault(test,0,0);
        if(k==4){AR(!n); continue;} AR(n>=(k==3 ? 4u : 1u));
        for(i=1;i<=n;++i){(void)hr_fault(test,i,0); (void)hr_fault(test,i,1);} total+=2*n;}
    printf("Wide post blocks: 127 post slots, rooted short inputs, closed-cell recovery and %zu rest allocation denial checks passed\n",total);
}
