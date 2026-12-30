/* Built-in Math gem. Uses only the public opaque ruby_core.h C API. */
#include <ruby_core.h>
#include <math.h>

#define TRY(expr) do { rb_status st=(expr); if (st!=RB_OK) return st; } while (0)
enum math_id {
    M_SQRT, M_SIN, M_COS, M_TAN, M_ASIN, M_ACOS, M_ATAN, M_ATAN2,
    M_EXP, M_LOG, M_LOG2, M_LOG10, M_HYPOT, M_CBRT, M_SINH, M_COSH, M_TANH
};
typedef struct math_op {
    const char *name;
    uint8_t id, binary;
} math_op;
/* Use integer IDs rather than function pointers so static initializers stay
 * constant expressions even when <math.h> functions are dllimport on MSVC. */
static math_op ops[]={
    {"sqrt",M_SQRT,0},{"sin",M_SIN,0},{"cos",M_COS,0},{"tan",M_TAN,0},
    {"asin",M_ASIN,0},{"acos",M_ACOS,0},{"atan",M_ATAN,0},{"atan2",M_ATAN2,1},
    {"exp",M_EXP,0},{"log",M_LOG,0},{"log2",M_LOG2,0},{"log10",M_LOG10,0},
    {"hypot",M_HYPOT,1},{"cbrt",M_CBRT,0},{"sinh",M_SINH,0},{"cosh",M_COSH,0},
    {"tanh",M_TANH,0}
};
static rb_status math_call(rb_handle_scope *sc,rb_handle self,uint32_t argc,
                           const rb_handle *args,rb_handle *out,void *ctx) {
    math_op *op=ctx;
    rb_handle error,math;
    double x,y=0,z;
    int base=op->id==M_LOG && argc==2;
    (void)self;
    if (argc!=(op->binary || base ? 2u : 1u)) {
        TRY(rb_get_constant(sc,NULL,"ArgumentError",&error));
        return rb_raise(sc,error,"wrong number of arguments");
    }
    TRY(rb_get_number(sc,args[0],&x));
    if (argc==2) { TRY(rb_get_number(sc,args[1],&y)); }
    if ((op->id==M_SQRT && x<0) ||
        ((op->id==M_LOG || op->id==M_LOG2 || op->id==M_LOG10) && (x<0 || (base && y<0))) ||
        ((op->id==M_ASIN || op->id==M_ACOS) && fabs(x)>1)) {
        TRY(rb_get_constant(sc,NULL,"Math",&math));
        TRY(rb_get_constant(sc,&math,"DomainError",&error));
        return rb_raise(sc,error,"Numerical argument is out of domain");
    }
    switch (op->id) {
    case M_SQRT: z=sqrt(x); break;
    case M_SIN: z=sin(x); break;
    case M_COS: z=cos(x); break;
    case M_TAN: z=tan(x); break;
    case M_ASIN: z=asin(x); break;
    case M_ACOS: z=acos(x); break;
    case M_ATAN: z=atan(x); break;
    case M_ATAN2: z=atan2(x,y); break;
    case M_EXP: z=exp(x); break;
    case M_LOG: z=log(x); break;
    case M_LOG2: z=log2(x); break;
    case M_LOG10: z=log10(x); break;
    case M_HYPOT: z=hypot(x,y); break;
    case M_CBRT: z=cbrt(x); break;
    case M_SINH: z=sinh(x); break;
    case M_COSH: z=cosh(x); break;
    default: z=tanh(x); break;
    }
    return rb_make_float(sc,base ? z/log(y) : z,out);
}
rb_status rb_gem_math_init(rb_handle_scope *sc) {
    rb_handle math,value,parent; size_t i;
    TRY(rb_define_module(sc,NULL,"Math",&math));
    TRY(rb_get_constant(sc,NULL,"StandardError",&parent));
    TRY(rb_define_class(sc,&math,"DomainError",&parent,&value));
    TRY(rb_make_float(sc,3.14159265358979323846,&value));
    TRY(rb_define_constant(sc,&math,"PI",value));
    TRY(rb_make_float(sc,2.71828182845904523536,&value));
    TRY(rb_define_constant(sc,&math,"E",value));
    for (i=0;i<sizeof(ops)/sizeof(*ops);++i) {
        uint8_t min_a = ops[i].binary ? 2u : 1u;
        uint8_t max_a = ops[i].id == M_LOG ? 2u : min_a;
        TRY(rb_define_leaf_module_function(sc,math,ops[i].name,math_call,&ops[i],
                                           min_a,max_a,RB_LEAF_MAY_ALLOC,RB_LEAF_RET_FLT_VAL));
    }
    return RB_OK;
}
