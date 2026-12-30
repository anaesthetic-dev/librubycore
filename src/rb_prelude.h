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
rb_status rb_image_load(rb_state *s, const unsigned char *bytes, size_t length, rb_code **out);

#endif
