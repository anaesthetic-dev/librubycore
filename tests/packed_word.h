#ifndef RB_TEST_PACKED_WORD_H
#define RB_TEST_PACKED_WORD_H
/* A corruption fixture can need more bits than its original instruction, or
 * a deliberately unaligned target. Give it real mutable WIDE32 records. */
static uint32_t *test_writable_words(rb_state *s,rb_code *c) {
    uint32_t n=c->word_count,slots=n/4,i,*old=c->words,*p,*tail; size_t before=rb_code_bytes(c);
    if (!(c->flags&C_WORD_MASK) || n>(1u<<24)) abort();
    p=rb_mem(s,NULL,0,((size_t)slots+1+n)*sizeof(*p)); if (!p) abort();
    p[slots]=n; tail=p+slots+1;
    for (i=0;i<n;i+=4) {
        p[i/4]=RB_I_WIDE32|i<<8; if (!rb_code_fetch(c,i,tail+i)) abort();
    }
    c->words=p; c->flags=(c->flags&~C_WORD_MASK)|C_WIDE; rb_mem(s,old,before,0); return tail;
}
#endif
