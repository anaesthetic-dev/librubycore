static rb_value dc_item(unsigned i) { return i%3==0 ? RB_NIL : i%3==1 ? RB_FALSE : rb_fixnum(i); }
/* At every cutoff, check every physical argument AND every nonargument gap.
 * Keep only the source and proc live across calls; close the result scope. */
static void dc_limit(rb_handle_scope *scope,unsigned heads) {
    char src[8192]="proc {|"; size_t k=strlen(src),extra; unsigned i,n; rb_handle p,b,a,o,v; rb_code *c; rb_state *s=scope->state;
    for(i=0;i<128;++i){k+=(size_t)snprintf(src+k,sizeof(src)-k,"%sv%u",i ? "," : "",i);
        if(i>=heads) k+=(size_t)snprintf(src+k,sizeof(src)-k,"=(g%u=%u)",i,1000+i);}
    extra=k; k+=(size_t)snprintf(src+k,sizeof(src)-k,"| [[");
    for(i=0;i<128;++i) k+=(size_t)snprintf(src+k,sizeof(src)-k,"%sv%u",i ? "," : "",i);
    k+=(size_t)snprintf(src+k,sizeof(src)-k,"],[");
    for(i=heads;i<128;++i) k+=(size_t)snprintf(src+k,sizeof(src)-k,"%sg%u",i==heads ? "" : ",",i);
    AR(k<sizeof(src)-4); memcpy(src+k,"]]}",4);
    p=ar_eval(scope,src,NULL); c=((rb_proc *)rb_header_of(ar_value(scope,p)))->code;
    {uint32_t pc=0; rb_parameters params; AR(rb_parameters_read(s,c,&params)==RB_OK && params.pre==heads && params.optional==128-heads);
     for(i=heads;i<128;++i){rb_parameter m=rb_parameter_at(c,i); AR(m.local==heads+2*(i-heads) && m.default_pc==pc); pc=rb_code_word(c,pc+2);}
     AR(rb_decompose_header(c)==pc);}
    b=ar_eval(scope,"a=[]; o={}; o[:a]=a; def o.to_ary(); self[:a]; end; binding",NULL); a=ar_eval(scope,"a",&b); o=ar_eval(scope,"o",&b);
    for(n=0;n<=129;++n){rb_handle_scope tmp; unsigned route; AR(rb_scope_open(s,&tmp)==RB_OK);
        for(route=0;route<2;++route){rb_array *out,*values,*gaps; rb_handle arg=route ? o : a;
            AR(rb_call(&tmp,p,"call",1,&arg,&v)==RB_OK && rb_type(ar_value(&tmp,v),RB_T_ARRAY)); out=(rb_array *)rb_header_of(ar_value(&tmp,v));
            AR(out->length==2 && rb_type(out->items[0],RB_T_ARRAY) && rb_type(out->items[1],RB_T_ARRAY));
            values=(rb_array *)rb_header_of(out->items[0]); gaps=(rb_array *)rb_header_of(out->items[1]); AR(values->length==128 && gaps->length==128-heads);
            for(i=0;i<128;++i){rb_value def=rb_fixnum(1000+i); AR(values->items[i]==(i<n ? dc_item(i) : i<heads ? RB_NIL : def));
                if(i>=heads) AR(gaps->items[i-heads]==(i<n ? RB_NIL : def));}}
        {rb_handle x; AR(rb_handle_push(&tmp,dc_item(n),&x)==RB_OK && rb_call(&tmp,a,"<<",1,&x,&v)==RB_OK);}
        AR(rb_scope_close(&tmp)==RB_OK);}
    memcpy(src+extra,",ex=0| nil}",sizeof(",ex=0| nil}")); AR(rb_eval(scope,src,strlen(src),NULL,&v)==RB_LIMIT); ar_number(scope,"40+2",NULL,42);
}
static void dc_header(rb_handle_scope *scope) {
    rb_handle h=ar_eval(scope,"proc {|a,b,x=(g=a; q=b),y=(k=x),z=(u=y),w=z| nil}",NULL),out;
    rb_code *c=((rb_proc *)rb_header_of(ar_value(scope,h)))->code;
    rb_parameter *map=(rb_parameter *)(void *)(c->metadata+c->argmap_offset); uint32_t body=rb_decompose_header(c),i,pc=map[4].default_pc;
    uint32_t local=map[4].local,last=c->word_count-4,saved[4];
    AR(rb_code_width(c)==RB_CODE_MIN_WIDTH && body>pc && last>body && rb_code_word(c,last)==OP_FINISH);
    /* Matching the opcode and the map is insufficient if slots alias or go backwards. */
    for(i=0;i<2;++i){uint32_t bad=map[3].local-i; AR(bad>=4); map[4].local=bad; test_set_word(c,pc+1,bad); AR(!rb_decompose_header(c));}
    map[4].local=local; test_set_word(c,pc+1,local);
    for(i=0;i<6;++i){map[i].default_pc^=4; AR(!rb_decompose_header(c)); map[i].default_pc^=4;}
    AR(rb_decompose_header(c)==body);
    /* A valid-looking copy outside the indexed header cannot reenter a default. */
    rb_code_fetch(c,last,saved); for(i=0;i<4;++i) test_set_word(c,last+i,rb_code_word(c,pc+i)); AR(rb_decompose_header(c)==body);
    AR(rb_call(scope,h,"call",0,NULL,&out)==RB_EXCEPTION && rb_header_of(ar_value(scope,out))->klass==(rb_class *)rb_header_of(scope->state->core[RB_CORE_RUNTIME_ERROR]));
    for(i=0;i<4;++i) test_set_word(c,last+i,saved[i]);
    AR(rb_call(scope,h,"call",0,NULL,&out)==RB_OK && ar_value(scope,out)==RB_NIL);
}
static void dc_far(rb_handle_scope *scope) {
    const char start[]="proc do |a,b,x=(if a; b; else; ",end[]="0; end),y=(q=x),z=(k=y),w=z;again| unless again; again=true; w=w+1; redo; end; w; ensure; nil; end";
    size_t i,k=sizeof(start)-1; char *src=malloc(k+16384*4+sizeof(end)); rb_handle h,o,out; rb_code *c; rb_parameter m;
    AR(src); memcpy(src,start,k); for(i=0;i<16384;++i){memcpy(src+k,"nil;",4); k+=4;} memcpy(src+k,end,sizeof(end));
    h=ar_eval(scope,src,NULL); free(src); c=((rb_proc *)rb_header_of(ar_value(scope,h)))->code; m=rb_parameter_at(c,5);
    AR(rb_code_width(c)==4 && rb_parameter_at(c,3).default_pc>UINT16_MAX && rb_decompose_header(c)==rb_code_word(c,m.default_pc+2));
    o=ar_eval(scope,"o={}; def o.to_ary(); [1,2,nil,4,41]; end; o",NULL); AR(rb_call(scope,h,"call",1,&o,&out)==RB_OK && ar_value(scope,out)==rb_fixnum(42));
}
static void dc_tests(void) {
    const char *compile="proc {|a,b,x=(g=b),y=(k=proc {g}),z=k.call,w=z+2| w}.call([1,40])";
    const char *failed[]={"[7,7,nil,:k,nil,:u,nil,nil]","[7,7,[7],[7],nil,:u,nil,nil]","[7,7,[7],[7],[[7]],[[7]],nil,nil]","[7,7,[7],[7],[[7]],[[7]],[[[7]]],nil]"};
    const char *edit="g=:g; k=:k; u=:u; x=:x; y=:y; z=:z; w=:w";
    hr_case stages={"o[:source]=[1,7]; proc {|a,b,x=(g=b; [g]),y=(k=x; [k]),z=(u=y; [u]),w=[z]| w}",edit,NULL,
        "i=bag.size-1; bag[i].eval('[b,g,x,k,y,u,z,w]')==[7,7,[7],[7],[[7]],[[7]],[[[7]]],[[[[7]]]]]"};
    const hr_case partial={"o[:source]=[1,7,nil,false]; proc {|a,b,x=(g=b),y=(k=x),z=(u=y; [u]),w=z| w}",edit,
        "bag[0].eval('[b,g,x,k,y,u,z,w]')==[7,:g,nil,:k,false,false,nil,nil]","i=bag.size-1; bag[i].eval('[g,k,z,w]')==[:g,:k,[false],[false]]"};
    char check[160]; ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle graph,b; unsigned calls=0; size_t n,m,i,compiler;
    dc_limit(&scope,1); dc_limit(&scope,63); dc_limit(&scope,126); dc_header(&scope); dc_far(&scope);
    graph=ar_eval(&scope,"class DcWait; def to_ary(); a=[]; Fiber.yield(binding); a; end; end; f=Fiber.new do |a,b,x=(g=b),y=(k=x; Fiber.yield(binding); k),z=(u=y),w=(Fiber.yield(binding); z);again| "
        "unless again; again=true; Fiber.yield(binding); redo; end; [b,g,x,k,y,u,z,w]; end; binding",NULL);
    b=ar_eval(&scope,"f.resume(DcWait.new)",&graph); ar_collect(s,&t); (void)ar_eval(&scope,"a=[1,7]",&b);
    b=ar_eval(&scope,"f.resume",&graph); ar_collect(s,&t); ar_true(&scope,"[g,x,k,y,u,z,w]==[7,7,7,nil,nil,nil,nil] && (k=20)==20",&b);
    b=ar_eval(&scope,"f.resume",&graph); ar_collect(s,&t); ar_true(&scope,"[k,y,u,z,w]==[20,20,20,20,nil] && (z=40)==40",&b);
    b=ar_eval(&scope,"f.resume",&graph); ar_collect(s,&t); ar_true(&scope,"w==40 && (w=42)==42",&b); ar_true(&scope,"f.resume==[7,7,7,20,20,20,40,42]",&graph);
    AR(rb_define_native(s,"dc_exit",wo_transfer,&calls)==RB_OK);
    ar_true(&scope,"def dc_home(o,t); home=binding; p=proc do |a,b,x=(g=b),y=(k=x),z=(u=y),w=(begin; t<<binding; dc_exit(home); ensure; t<<:default; end)| t<<:body; ensure; t<<:inner; end; "
        "begin; p.call(o); ensure; t<<:outer; end; end; o={}; def o.to_ary(); [1,2,nil]; end; t=[]; dc_home(o,t)==42 && t.size==3 && t[0].eval('[a,b,x,y,z,w,g,k,u]')==[1,2,nil,nil,nil,nil,nil,nil,nil] && t[1]==:default && t[2]==:outer",NULL);
    AR(calls==1); ar_close(&t,&scope);
    n=hr_fault(&stages,0,0); m=hr_fault(&partial,0,0); AR(n==8 && m==2);
    for(i=1;i<=n;++i){int len=snprintf(check,sizeof(check),"bag.size==1 && bag[0].eval('[b,g,x,k,y,u,z,w]')==%s",failed[(i-1)/2]); AR(len>0 && (size_t)len<sizeof(check));
        stages.failed=check; (void)hr_fault(&stages,i,0); (void)hr_fault(&stages,i,1);}
    for(i=1;i<=m;++i){(void)hr_fault(&partial,i,0); (void)hr_fault(&partial,i,1);}
    compiler=ar_compile_fault(compile,0,0); for(i=1;i<=compiler;++i){(void)ar_compile_fault(compile,i,0); (void)ar_compile_fault(compile,i,1);}
    printf("Default chains: all 128 slots and sparse locals; %zu compiler + %zu default allocation denial checks passed\n",2*compiler,2*(n+m));
}
