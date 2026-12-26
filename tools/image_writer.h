/* Shared host serializer. Encode only logical words and portable values. */
static void byte(unsigned n) { if (used==sizeof(image)) die("image limit"); image[used++]=(unsigned char)n; }
static void number(uint32_t n) { do { byte((n & 127u) | (n>127 ? 128u : 0u)); n>>=7; } while (n); }
static void u32(unsigned char *p, uint32_t n) { unsigned i; for (i=0;i<4;++i) { p[i]=(unsigned char)n; n>>=8; } }
static void value(rb_state *s, rb_value v);
static void code(rb_state *s, rb_code *c) {
    uint32_t i;
    if (c->cref || c->handler_count!=c->unwind_reserve) die("unsupported code record");
    number(rb_code_flags(c)); number(c->local_count); number(c->register_count); number(c->word_count);
    number(c->constant_count); number(c->metadata_bytes); number(c->argmap_offset); number(c->handler_count);
    for (i=0;i<c->word_count;++i) number(rb_code_word(c,i));
    for (i=0;i<c->handler_count;++i) {
        rb_handler *h=c->handlers+i; number(h->start_pc); number(h->end_pc); number(h->entry_pc); number(h->next);
        number(h->kind); number(h->transfer_mask); number(h->value_slot); number(h->resume_pc);
    }
    for (i=0;i<c->metadata_bytes;i+=sizeof(rb_site)) {
        rb_site site; memcpy(&site,c->metadata+i,sizeof(site));
        number(site.selector); number(site.args); number(site.argc); number(site.flags);
    }
    for (i=0;i<c->local_count;++i) value(s,c->local_names[i]);
    for (i=0;i<c->constant_count;++i) value(s,c->constants[i]);
}
static void value(rb_state *s, rb_value v) {
    uint64_t bits;
    if (v==RB_NIL) number(I_NIL);
    else if (v==RB_FALSE) number(I_FALSE);
    else if (v==RB_TRUE) number(I_TRUE);
    else if (rb_is_symbol(v)) {
        rb_name *name=(rb_name *)s->symbols[rb_symbol_index(v)].name; uint32_t i;
        number(I_SYMBOL); number(name->length); for (i=0;i<name->length;++i) byte(name->bytes[i]);
    } else if (v==s->core[RB_CORE_STANDARD_ERROR]) number(I_STANDARD_ERROR);
    else if (rb_type(v,RB_T_STRING)) {
        rb_string *str=(rb_string *)rb_header_of(v); number(str->h.flags & RB_OBJ_FROZEN ? I_FROZEN_STRING : I_STRING);
        number(str->length); for(uint32_t i=0;i<str->length;++i) byte(str->bytes[i]);
    }
    else if (rb_float_bits(v,&bits)) {number(I_FLOAT); number((uint32_t)bits); number((uint32_t)(bits>>32));}
    else if (rb_is_fixnum(v) || rb_type(v,RB_T_BIGINT)) {
        int negative; uint64_t n;
        if (rb_is_fixnum(v)) {int64_t x=rb_fixnum_get(v); negative=x<0; n=(uint64_t)(negative ? -x : x);}
        else {rb_bigint *b=(rb_bigint *)rb_header_of(v); if (b->length!=2) die("nonliteral Integer constant");
            negative=b->sign<0; n=b->limbs[0]|((uint64_t)b->limbs[1]<<32);}
        number(I_INTEGER); number((unsigned)negative); number((uint32_t)n); number((uint32_t)(n>>32));
    } else if (rb_type(v,RB_T_CODE)) { number(I_CODE); code(s,(rb_code *)rb_header_of(v)); }
    else die("unsupported constant kind");
}
