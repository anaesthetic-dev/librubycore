/* Look up the closest preceding source marker without allocating. */
static inline int64_t rb_code_location(const rb_code *code, uint32_t pc,
                                       const char **path, size_t *length) {
    uint32_t i, best=0;
    int64_t line=1;
    *path="(eval)"; *length=6;
    if (code && code->linemap_offset) for (i=code->linemap_offset-1;i+sizeof(rb_site)<=code->metadata_bytes;i+=sizeof(rb_site)) {
        rb_site m; memcpy(&m,code->metadata+i,sizeof(m));
        if ((m.flags & ~RB_LINE_FILE)==RB_META_LINE && m.selector>=best && m.selector<=pc) {
            uint32_t file=m.flags & RB_LINE_FILE; uint64_t bits=(uint64_t)m.argc<<32|m.args; memcpy(&line,&bits,8);best=m.selector;
            if (file && file<=code->constant_count && rb_type(code->constants[file-1],RB_T_STRING)) {
                rb_string *name=(rb_string *)rb_header_of(code->constants[file-1]); *path=(const char *)name->bytes; *length=name->length;
            }
        }
    }
    return line;
}
