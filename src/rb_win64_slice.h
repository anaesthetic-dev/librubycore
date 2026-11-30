/* Private ABI. Only the addition trial needs access to the state-local
 * weak cache and invocation serial. Both variants borrow one current frame. */
#ifdef RB_WIN64_ADD
typedef rb_state rb_slice_owner;
#define RB_SLICE_OWNER(s,f) (s)
#else
typedef rb_fiber rb_slice_owner;
#define RB_SLICE_OWNER(s,f) (f)
#endif
