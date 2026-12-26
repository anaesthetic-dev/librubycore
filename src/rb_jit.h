/* Private to the runtime and its diagnostics. PCs use logical bytecode units.
 * A loop at PC zero is distinct from entry to the enclosing method. */
#define RB_JIT_ENTRY UINT32_MAX
enum { RB_JIT_CAPACITY = 256, RB_JIT_PROBES = 8, RB_JIT_HOT = 64 };

typedef struct rb_jit_site {
    const rb_code *code; /* Weak. Cleared before its allocation is recycled. */
    uint32_t pc, hits;
} rb_jit_site;

typedef struct rb_jit_profile {
    rb_jit_site sites[RB_JIT_CAPACITY];
    uint64_t dropped;
} rb_jit_profile;

void rb_jit_record(rb_state *s, const rb_code *code, uint32_t pc);
void rb_jit_prune(rb_jit_profile *profile, uint8_t epoch);
void rb_jit_release(rb_state *s);

#define RB_JIT_LOOP(s,code,pc) do { \
    if ((s)->jit_enabled) rb_jit_record((s), (code), (pc)); \
} while (0)
#define RB_JIT_METHOD(s,code) RB_JIT_LOOP((s), (code), RB_JIT_ENTRY)
