static void mr_shape(rb_handle_scope *scope) {
    char src[4096]="proc {|"; size_t at=strlen(src); uint32_t i; rb_handle h,o,v; rb_code *c; rb_parameters p;
    static const char *const excluded[]={"proc {|a,b,*| b}","proc {|a,b,*,z| z}","proc {|a,b,*r,k:| k}",
        "proc {|a,b,*r,&blk| blk}","proc {|a,b=2,*r| b}","->(a,b,*r){r}"};
    for(i=0;i<sizeof(excluded)/sizeof(excluded[0]);++i){h=ar_eval(scope,excluded[i],NULL);
        c=((rb_proc *)rb_header_of(ar_value(scope,h)))->code; AR(!(c->flags & C_DECOMPOSE));}
    for(i=0;i<127;++i) at+=(size_t)snprintf(src+at,sizeof(src)-at,"a%u,",i);
    at+=(size_t)snprintf(src+at,sizeof(src)-at,"*r");
    for(i=0;i<130;++i) at+=(size_t)snprintf(src+at,sizeof(src)-at,"%cz%u",i ? ',' : ';',i);
    AR(at<=sizeof(src)-sizeof("| [a0,a126,r]}")); memcpy(src+at,"| [a0,a126,r]}",sizeof("| [a0,a126,r]}"));
    h=ar_eval(scope,src,NULL); c=((rb_proc *)rb_header_of(ar_value(scope,h)))->code;
    AR(rb_parameters_read(scope->state,c,&p)==RB_OK && p.pre==127 && p.rest==127 && rb_code_width(c)==2 && rb_code_word(c,1)==258);
    o=ar_eval(scope,"o={}; def o.to_ary(); a=[]; i=0; while i<129; a<<i; i=i+1; end; a; end; o",NULL);
    AR(rb_call(scope,h,"call",1,&o,&v)==RB_OK);
    { rb_array *a=(rb_array *)rb_header_of(ar_value(scope,v)),*r; AR(a->length==3 && a->items[0]==rb_fixnum(0) && a->items[1]==rb_fixnum(126));
      AR(rb_type(a->items[2],RB_T_ARRAY)); r=(rb_array *)rb_header_of(a->items[2]); AR(r->length==2 && r->items[0]==rb_fixnum(127) && r->items[1]==rb_fixnum(128)); }
    { unsigned char *map=c->metadata+c->argmap_offset; uint32_t bytes=c->metadata_bytes;
      for(i=0;i<128;++i){unsigned char *field=map+i*sizeof(rb_parameter)+offsetof(rb_parameter,kind); *field^=1;
          AR(!rb_decompose_header(c)); *field^=1;}
      c->metadata_bytes=c->argmap_offset+128*sizeof(rb_parameter)-1; AR(!rb_decompose_header(c)); c->metadata_bytes=bytes;
      AR(rb_decompose_header(c)); }
}
static void mr_tests(void) {
    static const char edit[]="old=r; old<<:saved; h=:x; b=:y; c=:z; r=:r";
    static const char failed[]="bag.size==1 && bag[0].eval('[h,b,c,r,old]')==[:x,:y,:z,:r,[:saved]]";
    static const hr_case cases[]={
        {"o[:source]=[42]; proc {|h,b,c,*r;old| r}",edit,failed,
         "k=bag.size-1; bag[k].eval('r<<8; [h,b,c,r,old]')==[42,nil,nil,[8],[:saved]] && o[:source]==[42]"},
        {"src<<11; src<<12; proc {|h,b,c,*r;old| r}",edit,failed,
         "k=bag.size-1; bag[k].eval('r<<13; [h,b,c,r,old]')==[1,2,3,[4,5,6,7,8,9,10,11,12,13],[:saved]] && src.size==12"}};
    ar_tracker t={0}; rb_handle_scope scope; rb_state *s=ar_open(&t,&scope); rb_handle b,hook,body; size_t shape,i,n,total=0;
    mr_shape(&scope);
    ar_true(&scope,"p=proc {|a,b,*r| [a,b,r]}; o={}; def o.to_ary(); [40,2,9]; end; "
        "p.call(o)==[40,2,[9]] && p.call(o,**{})==[o,nil,[]] && p.call([1,2],**nil)==[[1,2],nil,[]] && "
        "p.call(o,k:2)==[o,{k:2},[]] && begin; lambda {|a,b,*r| 0}.call(o); false; rescue ArgumentError; true; end",NULL);
    b=ar_eval(&scope,"o={}; def o.to_ary(); v=0; Fiber.yield(binding); [v,5,9,8]; end; "
        "f=Fiber.new do |_x,b,*_x;s| if s==nil; s=proc {_x}; Fiber.yield(binding); redo; end; s.call+b+binding.eval('_x')[0]; end; binding",NULL);
    hook=ar_eval(&scope,"f.resume(o)",&b); ar_collect(s,&t); ar_number(&scope,"v=34",&hook,34);
    body=ar_eval(&scope,"f.resume",&b); ar_collect(s,&t); ar_true(&scope,"b==5 && _x==[9,8] && (b=6)==6 && (_x=[2])==[2]",&body);
    ar_number(&scope,"f.resume",&b,42); ar_close(&t,&scope);
    for(shape=0;shape<2;++shape){n=hr_fault(&cases[shape],0,0); AR(n>=(shape ? 4u : 1u));
        for(i=1;i<=n;++i){(void)hr_fault(&cases[shape],i,0); (void)hr_fault(&cases[shape],i,1);} total+=2*n;}
    printf("Multiple leading/rest blocks: 127 leading cells, parked redo and %zu short/long rollback denial checks passed\n",total);
}
