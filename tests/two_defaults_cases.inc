/* The second OP_DEFAULT names a physical formal; either final SET can name a
 * different lexical cell. Follow checked forward skips to the true body. */
static void td_shape(rb_handle_scope *scope) {
    rb_handle h=ar_eval(scope,"proc do |a,_x=(q=a),_x=q;_x| _x; ensure; nil; end",NULL);
    rb_code *c=((rb_proc *)rb_header_of(ar_value(scope,h)))->code; rb_parameters p;
    uint32_t second=rb_code_word(c,2),body=rb_decompose_header(c),i;
    const uint32_t at[]={2,second,second+1,second+2,second+2,second+2,second+2,second+3,second-4,body-4,body-3,body-2,body-1,body};
    const uint32_t bad[]={body,OP_CONST,2,second,second+4,body-1,c->word_count,0,OP_GET,OP_GET,c->register_count,1,c->local_count,OP_DEFAULT};
    AR(rb_parameters_read(scope->state,c,&p)==RB_OK && p.pre==1 && p.optional==2 && !p.post && p.rest==RB_NO_INDEX);
    AR(rb_code_width(c)==RB_CODE_MIN_WIDTH && rb_code_word(c,second)==OP_DEFAULT && rb_code_word(c,second+1)==3 && rb_code_word(c,second+3)==1);
    AR(second>4 && body==rb_code_word(c,second+2) && body>second && rb_code_word(c,body)==OP_ENTER);
    AR(rb_code_word(c,second-1)==4 && rb_code_word(c,body-1)==4);
    for(i=0;i<sizeof(at)/sizeof(at[0]);++i){uint32_t old=rb_code_word(c,at[i]); test_set_word(c,at[i],bad[i]); AR(!rb_decompose_header(c)); test_set_word(c,at[i],old);}
    {unsigned char *m=c->metadata+c->argmap_offset+2*sizeof(rb_parameter);
     for(i=0;i<sizeof(rb_parameter);++i){m[i]^=1; AR(!rb_decompose_header(c)); m[i]^=1;}}
    AR(rb_decompose_header(c)==body);
}
static void td_wide(rb_handle_scope *scope) {
    uint32_t j,i; rb_handle val,o=ar_eval(scope,"o={}; def o.to_ary(); [40]; end; o",NULL);
    for(j=0;j<2;++j){size_t cap=100000,k; char *s=malloc(cap); rb_handle h,a; rb_code *c; uint32_t second,body;
        const char *end="0; end);again| if again==nil; again=true; y=y+1; redo; end; y; ensure; nil; end";
        AR(s); k=(size_t)snprintf(s,cap,"proc do |h,x=(if h; h; else; ");
        for(i=0;i<260;++i) k+=(size_t)snprintf(s+k,cap-k,"t%u=1;",i);
        k+=(size_t)snprintf(s+k,cap-k,"0; end),y=(if h; x+1; else; ");
        if(j) for(i=0;i<16384;++i){memcpy(s+k,"nil;",4); k+=4;}
        AR(k+strlen(end)<cap); memcpy(s+k,end,strlen(end)+1); h=ar_eval(scope,s,NULL); free(s);
        c=((rb_proc *)rb_header_of(ar_value(scope,h)))->code; second=rb_code_word(c,2); body=rb_decompose_header(c);
        AR(rb_code_width(c)==(j ? 4u : 2u) && second>UINT8_MAX && body>(unsigned)(j ? UINT16_MAX : UINT8_MAX));
        AR(rb_code_word(c,second+1)==262 && body==rb_code_word(c,second+2));
        AR(rb_call(scope,h,"call",1,&o,&val)==RB_OK && ar_value(scope,val)==rb_fixnum(42));
        a=ar_eval(scope,"o={}; def o.to_ary(); [1,2,9]; end; o",NULL);
        AR(rb_call(scope,h,"call",1,&a,&val)==RB_OK && ar_value(scope,val)==rb_fixnum(10));}
}
static void td_tests(void) {
    static const char edit[]="raise('provisional') unless h==o && x==nil && y==nil; q=:edited; h=99; x=88; y=77";
    static const char first[]="bag.size==1 && bag[0].eval('[h,q,x,y]')==[7,7,nil,nil]";
    static const char second[]="bag.size==1 && bag[0].eval('[h,q,x,y]')==[7,7,[7],nil]";
    const hr_case measure={"o[:source]=[7]; proc {|h,x=(q=h; [q]),y=x| y}",edit,first,"bag[0].eval('[h,q,x,y]')==[7,7,[7],[7]]"};
    hr_case both={"o[:source]=[7]; proc {|h,x=(q=h; [q]),y=[x,[q]]| y}",edit,NULL,"k=bag.size-1; bag[k].eval('[h,q,x,y]')==[7,7,[7],[[7],[7]]]"};
    const hr_case partial={"o[:source]=[7,nil]; proc {|h,x=(q=1),y=[x,q]| y}",edit,"bag.size==1 && bag[0].eval('[h,q,x,y]')==[7,:edited,nil,nil]","k=bag.size-1; bag[k].eval('[h,q,x,y]')==[7,:edited,nil,[nil,:edited]]"};
    const hr_case supplied={"o[:source]=[7,nil,false]; proc {|h,x=(q=1),y=[x,q]| y}",edit,NULL,"bag[0].eval('[h,q,x,y]')==[7,:edited,nil,false]"};
    const hr_case decline={"o[:source]=nil; proc {|h,x=(q=h),y=x| y}",edit,NULL,"bag[0].eval('[h,q,x,y]')==[99,99,99,99]"};
    const char *const excluded[]={"proc {|x=1,y=2,z=3,&b| x}","proc {|a,x=1,y=2,k:| k}","proc {|a,x=1,y=2,*r| r}","proc {|a,x=1,y=2,z| z}","proc {|a,x=1,y=2,&b| x}","->(a,x=1,y=2){y}"};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle graph,b; unsigned calls=0; size_t i,n,split,m;
    td_shape(&scope); td_wide(&scope);
    for(i=0;i<sizeof(excluded)/sizeof(excluded[0]);++i){rb_handle h=ar_eval(&scope,excluded[i],NULL); AR(!(((rb_proc *)rb_header_of(ar_value(&scope,h)))->code->flags & C_DECOMPOSE));}
    ar_true(&scope,"o={}; def o.to_ary(); [6,7]; end; p=proc {|h,x=(q=3),y=[x,q]| [h,x,y]}; "
        "p.call(o)==[6,7,[7,nil]] && p.call(o,**{})==[o,3,[3,3]] && p.call([1],**nil)==[[1],3,[3,3]] && "
        "p.call(2,k:3)==[2,{k:3},[{k:3},nil]] && lambda {|h,x=7,y=x| [h,x,y]}.call(o)==[o,7,7]",NULL);
    graph=ar_eval(&scope,"class TdWait; def to_ary(); a=[]; Fiber.yield(binding); a; end; end; "
        "f=Fiber.new do |h,x=(q=h; Fiber.yield(binding); q),y=(Fiber.yield(binding); x);again| if again==nil; again=true; Fiber.yield(binding); redo; end; [h,q,x,y]; end; binding",NULL);
    b=ar_eval(&scope,"f.resume(TdWait.new)",&graph); ar_collect(s,&t); (void)ar_eval(&scope,"a=[7]",&b);
    b=ar_eval(&scope,"f.resume",&graph); ar_collect(s,&t); ar_true(&scope,"[h,q,x,y]==[7,7,nil,nil] && (q=40)==40",&b);
    b=ar_eval(&scope,"f.resume",&graph); ar_collect(s,&t); ar_true(&scope,"[h,q,x,y]==[7,40,40,nil] && (x=42)==42",&b);
    b=ar_eval(&scope,"f.resume",&graph); ar_collect(s,&t); ar_true(&scope,"y==42 && (y=false)==false",&b); ar_true(&scope,"f.resume==[7,40,42,false]",&graph);
    AR(rb_define_native(s,"td_exit",wo_transfer,&calls)==RB_OK);
    ar_true(&scope,"def td_home(o,t); home=binding; p=proc do |h,x=(q=h; [q]),y=(begin; t<<binding; td_exit(home); ensure; t<<:default; end)| t<<:body; ensure; t<<:inner; end; "
        "begin; p.call(o); ensure; t<<:outer; end; end; o={}; def o.to_ary(); [7]; end; t=[]; td_home(o,t)==42 && t.size==3 && t[0].eval('[h,q,x,y]')==[7,7,[7],nil] && t[1]==:default && t[2]==:outer",NULL);
    AR(calls==1); ar_close(&t,&scope);
    split=hr_fault(&measure,0,0); n=hr_fault(&both,0,0); m=hr_fault(&partial,0,0); AR(split && n>split && m);
    for(i=1;i<=n;++i){both.failed=i<=split ? first : second; (void)hr_fault(&both,i,0); (void)hr_fault(&both,i,1);}
    for(i=1;i<=m;++i){(void)hr_fault(&partial,i,0); (void)hr_fault(&partial,i,1);}
    AR(!hr_fault(&supplied,0,0) && !hr_fault(&decline,0,0));
    printf("Two optional defaults: mapped cells, ordered commit, body restart and %zu allocation denial checks passed\n",2*(n+m));
}
