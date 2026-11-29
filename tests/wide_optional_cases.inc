/* Check every physical parameter on both sides of the default cutoff. Large
 * semicolon regions change the scratch index, not the number of arguments. */
static void wo_limit(rb_handle_scope *scope) {
    char src[4096]="proc {|",call[160]; size_t k=strlen(src),head_end; uint32_t i,j,body; rb_handle p,o,result; rb_code *c; rb_parameters args;
    const uint32_t lengths[]={0,1,126,127,128,133}; rb_state *s=scope->state;
    for(i=0;i<127;++i) k+=(size_t)snprintf(src+k,sizeof(src)-k,"h%u,",i);
    head_end=k; k+=(size_t)snprintf(src+k,sizeof(src)-k,"v=:omitted");
    for(i=0;i<130;++i) k+=(size_t)snprintf(src+k,sizeof(src)-k,"%ct%u",i ? ',' : ';',i);
    k+=(size_t)snprintf(src+k,sizeof(src)-k,"| [");
    for(i=0;i<127;++i) k+=(size_t)snprintf(src+k,sizeof(src)-k,"h%u,",i);
    AR(k<sizeof(src)-sizeof("v]}")); memcpy(src+k,"v]}",sizeof("v]}"));
    p=ar_eval(scope,src,NULL); c=((rb_proc *)rb_header_of(ar_value(scope,p)))->code; body=rb_decompose_header(c);
    AR(rb_parameters_read(s,c,&args)==RB_OK && args.pre==127 && args.optional==1 && !args.post && args.rest==RB_NO_INDEX);
    AR(body==rb_code_word(c,2) && body>4 && rb_code_word(c,1)==127 && c->local_count==258 && rb_code_width(c)==2);
    {unsigned char *map=c->metadata+c->argmap_offset+63*sizeof(rb_parameter); size_t n; uint16_t *words=(uint16_t *)c->words;
     for(n=0;n<sizeof(rb_parameter);++n){map[n]^=1; AR(!rb_decompose_header(c)); map[n]^=1;}
     words[1]=126; AR(!rb_decompose_header(c)); words[1]=127; c->flags+=1; words[1]=128; AR(!rb_decompose_header(c)); c->flags-=1; words[1]=127;
     AR(rb_decompose_header(c)==body);}
    for(j=0;j<sizeof(lengths)/sizeof(lengths[0]);++j){uint32_t n=lengths[j]; rb_array *a; rb_value last;
        int size=snprintf(call,sizeof(call),"o={}; def o.to_ary(); a=[]; i=0; while i<%u; a<<i; i=i+1; end; a; end; o",n); AR(size>0 && (size_t)size<sizeof(call));
        o=ar_eval(scope,call,NULL); AR(rb_call(scope,p,"call",1,&o,&result)==RB_OK && rb_type(ar_value(scope,result),RB_T_ARRAY));
        a=(rb_array *)rb_header_of(ar_value(scope,result)); AR(a->length==128);
        for(i=0;i<127;++i){AR(a->items[i]==(i<n ? rb_fixnum(i) : RB_NIL));}
        last=n>127 ? rb_fixnum(127) : rb_intern(s,"omitted",7); AR(a->items[127]==last);}
    memcpy(src+head_end,"extra,v=7| nil}",sizeof("extra,v=7| nil}")); AR(rb_eval(scope,src,strlen(src),NULL,&result)==RB_LIMIT); ar_number(scope,"40+2",NULL,42);
}
/* Compile real forward skips at both packed-width boundaries. The taken
 * default branch jumps over the padding; body redo must not reset v. */
static void wo_skips(rb_handle_scope *scope) {
    const uint32_t padding[]={70,16384}; const char start[]="proc do |a,b,v=(if b; b; else; ";
    const char end[]="0; end);again| if again==nil; again=true; v=v+1; redo; end; v; ensure; nil; end";
    uint32_t j; rb_handle o=ar_eval(scope,"o={}; def o.to_ary(); [20,41]; end; o",NULL),v;
    for(j=0;j<2;++j){size_t n=padding[j],i,k=sizeof(start)-1; char *text=malloc(k+4*n+sizeof(end)); rb_handle p; rb_code *c; uint32_t body;
        AR(text); memcpy(text,start,k); for(i=0;i<n;++i){memcpy(text+k,"nil;",4); k+=4;} memcpy(text+k,end,sizeof(end));
        p=ar_eval(scope,text,NULL); free(text); c=((rb_proc *)rb_header_of(ar_value(scope,p)))->code; body=rb_decompose_header(c);
        AR(rb_code_width(c)==(j ? 4u : 2u) && body>(unsigned)(j ? UINT16_MAX : UINT8_MAX) && body==rb_code_word(c,2) && rb_code_word(c,body)==OP_ENTER);
        AR(rb_call(scope,p,"call",1,&o,&v)==RB_OK && ar_value(scope,v)==rb_fixnum(42));
        {rb_handle direct=ar_eval(scope,"[1,2,8]",NULL); AR(rb_call(scope,p,"call",1,&direct,&v)==RB_OK && ar_value(scope,v)==rb_fixnum(9));}}
}
static rb_status wo_transfer(rb_handle_scope *scope,rb_handle self,uint32_t argc,const rb_handle *args,rb_handle *out,void *ctx) {
    rb_state *s=scope->state; rb_fiber *f=s->current; uint32_t i=f->frame_count,pc; rb_status st; uint64_t serial; (void)self;
    while(i && !(f->frames[i-1].code && (f->frames[i-1].code->flags & C_DECOMPOSE))) --i;
    AR(i && argc==1); --i; pc=f->frames[i].pc; serial=f->frames[i].invocation;
    AR(pc>4 && pc<rb_decompose_header(f->frames[i].code) && f->frames[i].handler!=RB_NO_INDEX);
    AR(rb_stack_reserve(s,f->value_capacity+1,f->frame_capacity+1,f->cont_capacity+1)==RB_OK); rb_collect(s);
    st=rb_eval(scope,"return 42",9,args,out); AR(st==RB_TRANSFER && f->transfer.kind==RB_X_RETURN);
    rb_collect(s); AR(f->frames[i].pc==pc && f->frames[i].invocation==serial); ++*(unsigned *)ctx; return st;
}
static void wo_tests(void) {
    static const char edit[]="raise('provisional') unless a==o && b==nil && c==nil && v==nil; a=:a; b=:b; c=:c; v=:v";
    static const hr_case cases[]={
        {"o[:source]=[40]; proc {|a,b,c,v=[a,[b,c]]| v}",edit,"bag.size==1 && bag[0].eval('[a,b,c,v]')==[40,nil,nil,nil]","k=bag.size-1; bag[k].eval('[a,b,c,v]')==[40,nil,nil,[40,[nil,nil]]]"},
        {"o[:source]=[1,2,3]; proc {|a,b,c,v=[a,[b,c]]| v}",edit,"bag.size==1 && bag[0].eval('[a,b,c,v]')==[1,2,3,nil]","k=bag.size-1; bag[k].eval('[a,b,c,v]')==[1,2,3,[1,[2,3]]]"},
        {"o[:source]=[1,2,3,nil,5]; proc {|a,b,c,v=raise('default')| v}",edit,NULL,"bag[0].eval('[a,b,c,v]')==[1,2,3,nil]"},
        {"o[:source]=nil; proc {|a,b,c,v=b| v}",edit,NULL,"bag[0].eval('[a,b,c,v]')==[:a,:b,:c,:b]"}};
    static const char *const excluded[]={"proc {|a,b,v=0,w=1,c| w}","proc {|a,b,v=0,c| v}","proc {|a,b,v=0,*r| r}",
        "proc {|a,b,v=0,k:| k}","proc {|a,b,v=0,**nil| v}","proc {|a,b,v=0,&blk| v}","->(a,b,v=0){v}"};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,park; unsigned calls=0; size_t i,j,total=0;
    wo_limit(&scope); wo_skips(&scope);
    for(i=0;i<sizeof(excluded)/sizeof(excluded[0]);++i){rb_handle h=ar_eval(&scope,excluded[i],NULL); AR(!(((rb_proc *)rb_header_of(ar_value(&scope,h)))->code->flags & C_DECOMPOSE));}
    b=ar_eval(&scope,"class WoWait; def to_ary(); a=[1]; Fiber.yield(binding); a; end; end; f=Fiber.new do |a,b,_x,_x=(Fiber.yield(binding); a+b);again| "
        "if again==nil; again=true; Fiber.yield(binding); redo; end; [_x,binding.eval('_x')]; end; binding",NULL);
    park=ar_eval(&scope,"f.resume(WoWait.new)",&b); ar_collect(s,&t); (void)ar_eval(&scope,"a=[35,7,9]",&park);
    park=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_true(&scope,"a==35 && b==7 && _x==nil && (_x=2)==2",&park);
    park=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_true(&scope,"_x==2 && (_x=8)==8",&park); ar_true(&scope,"f.resume==[42,8]",&b);
    AR(rb_define_native(s,"wo_transfer",wo_transfer,&calls)==RB_OK);
    ar_true(&scope,"def wo_home(o,t); home=binding; p=proc do |a,b,c,v=(begin; t<<[a,b,c]; wo_transfer(home); ensure; t<<:default; end)| t<<:body; ensure; t<<:inner; end; "
        "begin; p.call(o); ensure; t<<:outer; end; end; t=[]; o={}; def o.to_ary(); [5,7]; end; [wo_home(o,t),t]==[42,[[5,7,nil],:default,:outer]]",NULL); AR(calls==1); ar_close(&t,&scope);
    for(j=0;j<sizeof(cases)/sizeof(cases[0]);++j){size_t n=hr_fault(&cases[j],0,0); if(j<2){AR(n>=4);}else{AR(!n);}
        for(i=1;i<=n;++i){(void)hr_fault(&cases[j],i,0); (void)hr_fault(&cases[j],i,1);} total+=2*n;}
    printf("Wide optional blocks: 127 heads, wide skips, native default transfer and %zu default allocation denial checks passed\n",total);
}
