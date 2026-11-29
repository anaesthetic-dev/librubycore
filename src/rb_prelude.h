#ifndef RB_PRELUDE_H
#define RB_PRELUDE_H

/* Private, versioned image ABI. Integers are canonical unsigned LEB128, not
 * native layouts. This initial format deliberately admits a small code subset. */
#define RB_IMAGE_VERSION 1u
#define RB_IMAGE_LIMIT (64u * 1024u)
enum { I_NIL, I_FALSE, I_TRUE, I_SYMBOL, I_CODE };
enum { P_BLOCK_GIVEN, P_ENUMERATOR, P_PACK, P_YIELD_PACKET, P_SAME, P_SEND, P_ALIAS, P_COUNT };
rb_step rb_primitive_step(rb_state *s, uint32_t frame, uint32_t destination, uint32_t offset);
rb_status rb_image_load(rb_state *s, const unsigned char *bytes, size_t length, rb_code **out);
rb_status rb_prelude_init(rb_state *s);
extern const unsigned char rb_prelude_image[];
extern const size_t rb_prelude_image_size;

#endif
