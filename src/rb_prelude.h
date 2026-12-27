#ifndef RB_PRELUDE_H
#define RB_PRELUDE_H

/* Private, versioned image ABI. Integers are canonical unsigned LEB128, not
 * native layouts. V2 stores separately scoped, verified source units. */
#define RB_RBC_VERSION 1u
#define RB_RBC_LIMIT (8u*1024u*1024u)
rb_status rb_rbc_load(rb_state *,const unsigned char *,size_t,const char *,rb_code **);
#define RB_IMAGE_VERSION 2u
#define RB_IMAGE_LIMIT (64u * 1024u)
enum { I_NIL, I_FALSE, I_TRUE, I_SYMBOL, I_CODE, I_INTEGER, I_FLOAT, I_STRING, I_STANDARD_ERROR, I_FROZEN_STRING };
enum { P_BLOCK_GIVEN, P_ENUMERATOR, P_PACK, P_YIELD_PACKET, P_SAME, P_SEND, P_ALIAS, P_ARRAY_APPEND,
       P_RECEIVER_ENUMERATOR, P_INTEGER_ORDER, P_COMPARISON_ACTIVE,
       P_ARGUMENT_COUNT, P_RANGE_PART, P_HASH_PAIRS,
       P_RANGE_COUNT, P_HASH_SIZE, P_REGISTER_COMPARE, P_REGISTER_RANGE_SIZE,
       P_REGISTER_RANGE_EACH, P_COMPARISON_ORDER, P_BUILTIN_ARRAY_EACH, P_COUNT };
rb_step rb_primitive_step(rb_state *s, uint32_t frame, uint32_t destination, uint32_t offset);
rb_status rb_image_load(rb_state *s, const unsigned char *bytes, size_t length, rb_code **out);
rb_status rb_prelude_init(rb_state *s);
extern const unsigned char rb_prelude_image[];
extern const size_t rb_prelude_image_size;

#endif
