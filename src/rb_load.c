#if !defined(_WIN32) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#include "rb_internal.h"
#include <stdio.h>
#include <sys/stat.h>

#ifdef _WIN32
#define PATH_CAP _MAX_PATH
static int separator(int c) { return c=='/' || c=='\\'; }
static int canonical(const char *path,char *out) {
    struct _stat info;
    return _fullpath(out,path,PATH_CAP) && !_stat(out,&info) && (info.st_mode&_S_IFMT)==_S_IFREG;
}
#else
#define PATH_CAP PATH_MAX
static int separator(int c) { return c=='/'; }
static int canonical(const char *path,char *out) {
    struct stat info;
    return realpath(path,out) && !stat(out,&info) && S_ISREG(info.st_mode);
}
#endif

rb_status rb_load_init(rb_state *s) {
    static const char *const names[]={"$LOAD_PATH","$LOADED_FEATURES","$:","$\""};
    rb_table *globals=rb_table_new(s,RB_TABLE_PAIRS);
    rb_method *driver; unsigned i;
    if (!globals) return RB_OOM;
    rb_root_store(s,&s->core[RB_CORE_GLOBALS],rb_heap_value(globals));
    for (i=0;i<4;++i) {
        unsigned slot=i%2 ? RB_CORE_FEATURES : RB_CORE_LOAD_PATH;
        rb_value sym=rb_intern(s,names[i],strlen(names[i]));
        rb_status status;
        if (sym==RB_UNDEF) return RB_OOM;
        if (i<2) {
            rb_header *a=rb_object_new(s,RB_T_ARRAY,sizeof(rb_array),RB_CORE_ARRAY);
            if (!a) return RB_OOM;
            rb_root_store(s,&s->core[slot],rb_heap_value(a));
        }
        status=rb_table_set(s,globals,sym,s->core[slot]);
        if (status!=RB_OK) return status;
    }
    driver=(rb_method *)rb_object_new(s,RB_T_METHOD,sizeof(*driver),RB_CORE_COUNT);
    if (!driver) return RB_OOM;
    driver->selector=RB_NIL; driver->builtin_id=B_AUTOLOAD_DRIVER;
    rb_root_store(s,&s->core[RB_CORE_AUTOLOAD_DRIVER],rb_heap_value(driver));
    return RB_OK;
}
static rb_status load_error(rb_state *s,const char *name) {
    char message[512];
    snprintf(message,sizeof(message),"cannot load such file -- %.464s",name);
    return rb_fail(s,RB_CORE_LOAD_ERROR,message);
}
static int suffix(const char *name,const char *ending) {
    size_t n=strlen(name),m=strlen(ending);
    return n>=m && !memcmp(name+n-m,ending,m);
}
/* Read only regular files. Temporary bytes use the host allocator and count
 * towards the state limit even while the decoder/compiler is active. */
static rb_status read_code(rb_state *s,const char *path,rb_code **out) {
    FILE *stream=fopen(path,"rb");
    long end; size_t n; unsigned char *bytes;
    rb_status status; int ok;
    *out=NULL;
    if (!stream) return load_error(s,path);
    if (fseek(stream,0,SEEK_END) || (end=ftell(stream))<0 || fseek(stream,0,SEEK_SET)) {
        fclose(stream); return load_error(s,path);
    }
    n=(size_t)end;
    if (n>(suffix(path,".rbc") ? RB_RBC_LIMIT : RB_SOURCE_LIMIT)) {
        fclose(stream); return rb_fail(s,RB_CORE_LOAD_ERROR,"file exceeds the 8 MiB limit");
    }
    bytes=rb_mem(s,NULL,0,n+1);
    if (!bytes) { fclose(stream); return RB_OOM; }
    ok=fread(bytes,1,n,stream)==n && fgetc(stream)==EOF && !ferror(stream);
    if (fclose(stream) || !ok) status=load_error(s,path);
    else if (suffix(path,".rbc")) status=rb_rbc_load(s,bytes,n,path,out);
    else {
        rb_value text=rb_string_new(s,(const char *)bytes,n),file=rb_string_new(s,path,strlen(path));
        status=text==RB_UNDEF || file==RB_UNDEF ? RB_OOM : rb_compile_named(s,text,NULL,file,1,out);
    }
    rb_mem(s,bytes,n+1,0);
    return status;
}
rb_status rb_file_code(rb_state *s,const char *path,rb_code **out) {
    char resolved[PATH_CAP];
    return canonical(path,resolved) ? read_code(s,resolved,out) : load_error(s,path);
}

static rb_string *caller_path(rb_fiber *f,uint32_t index) {
    while (index) {
        rb_code *code=f->frames[--index].code;
        rb_site m; uint32_t file;
        if (!code) continue;
        if (!code->linemap_offset) return NULL;
        memcpy(&m,code->metadata+code->linemap_offset-1,sizeof(m));
        file=m.flags&RB_LINE_FILE;
        if (!file || file>code->constant_count || !rb_type(code->constants[file-1],RB_T_STRING)) return NULL;
        return (rb_string *)rb_header_of(code->constants[file-1]);
    }
    return NULL;
}
static int candidate(const unsigned char *dir,size_t count,const char *name,int load,char *out) {
    char path[PATH_CAP]; size_t n=strlen(name);
    if (count+n+6>sizeof(path) || (count && memchr(dir,0,count))) return 0;
    if (count) {
        memcpy(path,dir,count);
        if (!separator(dir[count-1])) path[count++]='/';
    }
    memcpy(path+count,name,n+1);
    if (load || suffix(name,".rb") || suffix(name,".rbc")) return canonical(path,out);
    memcpy(path+count+n,".rb",4);
    if (canonical(path,out)) return 1;
    memcpy(path+count+n,".rbc",5);
    return canonical(path,out);
}
static rb_status resolve(rb_state *s,uint32_t frame,unsigned id,rb_string *str,char *out) {
    rb_array *paths=(rb_array *)rb_header_of(s->core[RB_CORE_LOAD_PATH]);
    char name[PATH_CAP]; uint32_t i; int load=id==B_LOAD;
    if (!str->length || str->length>=sizeof(name)) return rb_fail(s,RB_CORE_LOAD_ERROR,"invalid file path");
    if (memchr(str->bytes,0,str->length)) return rb_fail(s,RB_CORE_ARGUMENT_ERROR,"path contains null byte");
    memcpy(name,str->bytes,str->length); name[str->length]=0;
    if (separator(name[0])
#ifdef _WIN32
        || (name[1]==':' && separator(name[2]))
#endif
    ) {
        if (candidate(NULL,0,name,load,out)) return RB_OK;
    } else if (id==B_REQUIRE_RELATIVE) {
        rb_string *origin=caller_path(s->current,frame); uint32_t n;
        if (!origin || (origin->length==2 && !memcmp(origin->bytes,"-e",2)))
            return rb_fail(s,RB_CORE_LOAD_ERROR,"cannot infer basepath");
        n=origin->length;
        while (n && !separator(origin->bytes[n-1])) --n;
        if (candidate(origin->bytes,n,name,0,out)) return RB_OK;
    } else if (name[0]=='.' && (separator(name[1]) || (name[1]=='.' && separator(name[2])))) {
        if (candidate(NULL,0,name,load,out)) return RB_OK;
    } else {
        for (i=0;i<paths->length;++i) {
            rb_string *dir;
            if (!rb_type(paths->items[i],RB_T_STRING)) return rb_fail(s,RB_CORE_TYPE_ERROR,"load path must be String");
            dir=(rb_string *)rb_header_of(paths->items[i]);
            if (candidate(dir->bytes,dir->length,name,load,out)) return RB_OK;
        }
        if (load && candidate(NULL,0,name,1,out)) return RB_OK;
    }
    return load_error(s,name);
}

static int same_path(rb_value v,const char *path,size_t n) {
    rb_string *p;
    if (!rb_type(v,RB_T_STRING)) return 0;
    p=(rb_string *)rb_header_of(v);
    return p->length==n && !memcmp(p->bytes,path,n);
}
/* Pending requires are owned by their continuation. Unwind and abandoned
 * fibers drop them without publishing a half-loaded feature. */
static int pending(rb_fiber *f,uint32_t before,const char *path,size_t n) {
    while (f) {
        while (before) {
            rb_frame *r=&f->frames[--before]; unsigned id;
            if (!(r->flags&RB_F_BUILTIN)) continue;
            id=r->method->builtin_id;
            if ((id==B_REQUIRE || id==B_REQUIRE_RELATIVE || id==B_AUTOLOAD_DRIVER) &&
                same_path(f->values[r->base+r->argc],path,n)) return 1;
        }
        f=f->resumer;
        if (f) before=f->frame_count;
    }
    return 0;
}
static rb_step load_fail(rb_state *s,rb_status status) {
    if (status==RB_LIMIT) return rb_builtin_error(s,RB_CORE_RANGE_ERROR,"loader resource limit exceeded");
    return rb_builtin_fail(s,status);
}
static rb_step autoload_register(rb_state *s,rb_frame *r,int query) {
    rb_value *args=s->current->values+r->base,owner=r->self,name,path,found;
    rb_class *klass; rb_autoload *entry; rb_name *symbol; rb_status status;
    if (r->argc!=(query ? 1u : 2u)) return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"wrong number of arguments");
    if (!rb_type(owner,RB_T_MODULE) && !rb_type(owner,RB_T_CLASS)) owner=s->core[RB_CORE_OBJECT];
    klass=(rb_class *)rb_header_of(owner);
    name=args[0];
    if (rb_type(name,RB_T_STRING)) {
        rb_string *str=(rb_string *)rb_header_of(name);
        name=rb_intern(s,(const char *)str->bytes,str->length);
        if (name==RB_UNDEF) return load_fail(s,RB_OOM);
    }
    if (!rb_is_symbol(name)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"constant name must be a Symbol or String");
    symbol=(rb_name *)s->symbols[rb_symbol_index(name)].name;
    if (!symbol->length || symbol->bytes[0]<'A' || symbol->bytes[0]>'Z')
        return rb_builtin_error(s,RB_CORE_NAME_ERROR,"invalid constant name");
    found=rb_table_get(klass->constants,name);
    if (query) return rb_builtin_return(s,rb_type(found,RB_T_AUTOLOAD) ? ((rb_autoload *)rb_header_of(found))->path : RB_NIL);
    if (!rb_type(args[1],RB_T_STRING)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"path must be String");
    if (!((rb_string *)rb_header_of(args[1]))->length) return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"empty file name");
    if (found!=RB_UNDEF && !rb_type(found,RB_T_AUTOLOAD)) return rb_builtin_return(s,RB_NIL);
    path=rb_string_copy(s,(rb_string *)rb_header_of(args[1]));
    if (path==RB_UNDEF) return load_fail(s,RB_OOM);
    rb_header_of(path)->flags|=RB_OBJ_FROZEN;
    entry=(rb_autoload *)rb_object_new(s,RB_T_AUTOLOAD,sizeof(*entry),RB_CORE_OBJECT);
    if (!entry) return load_fail(s,RB_OOM);
    rb_gc_store(s,&entry->h,&entry->name,name);
    rb_gc_store(s,&entry->h,&entry->owner,owner);
    rb_gc_store(s,&entry->h,&entry->path,path);
    status=rb_const_store(s,klass,name,rb_heap_value(entry));
    return status==RB_OK ? rb_builtin_return(s,RB_NIL) : load_fail(s,status);
}
static rb_step finish_autoload(rb_state *s,rb_autoload *entry,int completed) {
    rb_class *owner=(rb_class *)rb_header_of(entry->owner);
    rb_value value=rb_table_get(owner->constants,entry->name);
    if (value!=RB_UNDEF && !rb_type(value,RB_T_AUTOLOAD)) return rb_builtin_return(s,value);
    if (completed && value==rb_heap_value(entry)) {
        rb_table *t=owner->constants; uint32_t i;
        for (i=0;i<t->used;++i) if (t->pairs[i].key==entry->name) {
            t->pairs[i].key=t->pairs[i].value=RB_UNDEF; --t->live; ++t->mutation;
            rb_lookup_changed(s); break;
        }
    }
    return rb_builtin_error(s,RB_CORE_NAME_ERROR,"autoload did not define the constant");
}
rb_step rb_load_step(rb_state *s,uint32_t frame,unsigned id) {
    rb_fiber *f=s->current; rb_frame *r=f->frames+frame;
    rb_cont *c=f->continuations+r->continuation;
    rb_autoload *entry=id==B_AUTOLOAD_DRIVER ? (rb_autoload *)rb_header_of(r->self) : NULL;
    rb_array *features=(rb_array *)rb_header_of(s->core[RB_CORE_FEATURES]);
    rb_value input,path; rb_status status; rb_code *code;
    rb_target home={0,0}; uint32_t slot=r->base+r->argc,i;
    char resolved[PATH_CAP]; size_t n;
    if (id==B_AUTOLOAD || id==B_AUTOLOAD_P) return autoload_register(s,r,id==B_AUTOLOAD_P);
    if (c->stage) {
        if (id!=B_LOAD) {
            if (features->h.flags&RB_OBJ_FROZEN) return rb_builtin_error(s,RB_CORE_FROZEN_ERROR,"frozen features");
            status=rb_array_append(s,features,f->values[slot]);
            if (status!=RB_OK) return load_fail(s,status);
        }
        return entry ? finish_autoload(s,entry,1) : rb_builtin_return(s,RB_TRUE);
    }
    if (!entry && r->argc!=1 && !(id==B_LOAD && r->argc==2)) return rb_builtin_error(s,RB_CORE_ARGUMENT_ERROR,"wrong number of arguments");
    input=entry ? entry->path : f->values[r->base];
    if (!rb_type(input,RB_T_STRING)) return rb_builtin_error(s,RB_CORE_TYPE_ERROR,"path must be String");
    if (id==B_REQUIRE || id==B_AUTOLOAD_DRIVER) {
        rb_string *str=(rb_string *)rb_header_of(input);
        const rb_gem_desc *gem=NULL;
        if (str->length && str->bytes[0]!='.' &&
            !memchr(str->bytes,0,str->length) && !memchr(str->bytes,'/',str->length) &&
            !memchr(str->bytes,'\\',str->length))
            gem=rb_gems_find(s,(const char *)str->bytes,str->length);
        if (gem) {
            n=str->length;
            for (i=0;i<features->length;++i) if (same_path(features->items[i],gem->name,n))
                return entry ? finish_autoload(s,entry,1) : rb_builtin_return(s,RB_FALSE);
            if (pending(f,frame,gem->name,n)) return entry ? finish_autoload(s,entry,0) : rb_builtin_return(s,RB_FALSE);
            if (features->h.flags&RB_OBJ_FROZEN) return rb_builtin_error(s,RB_CORE_FROZEN_ERROR,"frozen features");
            path=rb_string_new(s,gem->name,n);
            if (path==RB_UNDEF) return load_fail(s,RB_OOM);
            rb_header_of(path)->flags|=RB_OBJ_FROZEN;
            rb_root_store(s,&f->values[slot],path);
            if (gem->init) {
                status=rb_install_builtin(s,gem->init);
                if (status!=RB_OK) return load_fail(s,status);
                f=s->current; r=f->frames+frame; c=f->continuations+r->continuation;
                features=(rb_array *)rb_header_of(s->core[RB_CORE_FEATURES]);
                if (entry) entry=(rb_autoload *)rb_header_of(r->self);
            }
            if (gem->image && gem->image_size && *gem->image_size) {
                status=rb_image_load(s,gem->image,*gem->image_size,&code);
                if (status!=RB_OK) return load_fail(s,status);
                c->stage=1;
                status=rb_push_code(s,code,NULL,NULL,s->core[RB_CORE_TOP_SELF],home,0,0,slot+1);
                return status==RB_OK ? RB_STEP_DISPATCH : load_fail(s,status);
            }
            if (features->h.flags&RB_OBJ_FROZEN) return rb_builtin_error(s,RB_CORE_FROZEN_ERROR,"frozen features");
            status=rb_array_append(s,features,f->values[slot]);
            if (status!=RB_OK) return load_fail(s,status);
            return entry ? finish_autoload(s,entry,1) : rb_builtin_return(s,RB_TRUE);
        }
    }
    status=resolve(s,frame,id,(rb_string *)rb_header_of(input),resolved);
    if (status!=RB_OK) return load_fail(s,status);
    n=strlen(resolved);
    if (id!=B_LOAD) {
        for (i=0;i<features->length;++i) if (same_path(features->items[i],resolved,n))
            return entry ? finish_autoload(s,entry,1) : rb_builtin_return(s,RB_FALSE);
        if (pending(f,frame,resolved,n)) return entry ? finish_autoload(s,entry,0) : rb_builtin_return(s,RB_FALSE);
        if (features->h.flags&RB_OBJ_FROZEN) return rb_builtin_error(s,RB_CORE_FROZEN_ERROR,"frozen features");
        path=rb_string_new(s,resolved,n);
        if (path==RB_UNDEF) return load_fail(s,RB_OOM);
        rb_header_of(path)->flags|=RB_OBJ_FROZEN;
        rb_root_store(s,&f->values[slot],path);
    }
    status=read_code(s,resolved,&code);
    if (status!=RB_OK) return load_fail(s,status);
    input=s->core[RB_CORE_TOP_SELF];
    if (id==B_LOAD && r->argc==2 && rb_truthy(f->values[r->base+1])) {
        rb_value wrap=f->values[r->base+1];
        rb_class *module;
        rb_cref *cref;
        if (rb_type(wrap,RB_T_MODULE)) module=(rb_class *)rb_header_of(wrap);
        else {
            module=(rb_class *)rb_object_new(s,RB_T_MODULE,sizeof(*module),RB_CORE_MODULE);
            if (!module) return load_fail(s,RB_OOM);
            module->name=module->attached=RB_NIL;
            status=rb_class_prepare(s,module);
            if (status!=RB_OK) return load_fail(s,status);
        }
        cref=rb_new_cref(s,module,NULL,1);
        if (!cref) return load_fail(s,RB_OOM);
        rb_gc_link(s,&code->h,&cref->h); code->cref=cref;
        input=rb_heap_value(module);
    }
    c->stage=1;
    status=rb_push_code(s,code,NULL,NULL,input,home,0,0,slot+1);
    return status==RB_OK ? RB_STEP_DISPATCH : load_fail(s,status);
}
