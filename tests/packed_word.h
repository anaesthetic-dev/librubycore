#ifndef RB_TEST_PACKED_WORD_H
#define RB_TEST_PACKED_WORD_H
/* Mutate logical operands in fixtures without assuming the chosen storage. */
static void test_set_word(rb_code *c,uint32_t pc,uint32_t value) {
    unsigned width=rb_code_width(c),i;
    unsigned char *bytes=(unsigned char *)c->words;
    if (pc>=c->word_count || (width<4 && value>=(UINT32_C(1)<<(width*8)))) abort();
    for (i=0;i<width;++i) bytes[(size_t)pc*width+i]=(unsigned char)(value>>(8*i));
}
#endif
