#include "../src/rb_machine.h"
#include "../src/rb_opcode.h"
#include "../src/rb_core.h"

#ifdef RB_CHECK_ASM_OFFSETS
#include "rb_asm_offsets.h"
#define RB_OFFSET(name, expr) _Static_assert(RB_ASM_##name == (expr), "Assembly layout: " #name);
#else
#define RB_OFFSET(name, expr) const uint32_t rb_layout_##name = (expr);
#endif
#include "offsets.def"
