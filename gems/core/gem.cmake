# Built-in Core Ruby library (Comparable, Enumerable, Hash#any?, Range).
# Compiled by rb_prelude_gen into the core RBCP v2 image (with checked-in snapshot
# for direct cc bootstrap and hostless cross-compilation).
set(RB_GEM_PROFILES core standard)
set(RB_GEM_NO_C_INIT ON)
set(RB_GEM_BUILTIN_PRELUDE ON)
