/* Private to the counted Windows VM and its observer. Record the first actual
 * rejection; do not probe the weak lookup cache a second time for statistics. */
#ifdef RB_COUNT_SLICE
enum rb_send_guard {
    SG_INLINE, SG_KEY, SG_STALE, SG_TARGET, SG_OPERANDS, SG_PACKET, SG_SWEEP,
    SG_SERIAL, SG_RESULT, SG_DISABLED, SG_INVALID, SG_COUNT
};
void rb_observe_send_guard(rb_state *,const rb_frame *,rb_value,enum rb_send_guard,unsigned builtin);
void rb_observe_send_setup(rb_state *,uint32_t callers,rb_status);
#define RB_SEND_BODY(s,r,selector,why,id) rb_observe_send_guard(s,r,selector,why,id)
#define RB_SEND_SETUP(s,callers,status) rb_observe_send_setup(s,callers,status)
#else
#define RB_SEND_BODY(s,r,selector,why,id) ((void)0)
#define RB_SEND_SETUP(s,callers,status) ((void)0)
#endif
#define RB_SEND_GUARD(s,r,selector,why) RB_SEND_BODY(s,r,selector,why,0)
