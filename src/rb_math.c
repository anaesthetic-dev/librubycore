/* BUILTIN extension. This file deliberately has no access to VM internals. */
#include "../include/ruby_core.h"
#include <math.h>

#define TRY(expr) do { rb_status st=(expr); if (st!=RB_OK) return st; } while (0)
typedef struct math_op {
    const char *name;
    double (*unary)(double);
    double (*binary)(double,double);
} math_op;
/* Wrap dllimport C99 math functions so static table initializers stay constant on MSVC /MD. */
static double math_hypot(double x, double y) { return hypot(x, y); }
static double math_cbrt(double x) { return cbrt(x); }
static math_op ops[]={
    {"sqrt",sqrt,NULL},{"sin",sin,NULL},{"cos",cos,NULL},{"tan",tan,NULL},
    {"asin",asin,NULL},{"acos",acos,NULL},{"atan",atan,NULL},{"atan2",NULL,atan2},
    {"exp",exp,NULL},{"log",log,NULL},{"log2",log2,NULL},{"log10",log10,NULL},
    {"hypot",NULL,math_hypot},{"cbrt",math_cbrt,NULL},{"sinh",sinh,NULL},{"cosh",cosh,NULL},
    {"tanh",tanh,NULL}
};
static rb_status math_call(rb_handle_scope *sc,rb_handle self,uint32_t argc,
                           const rb_handle *args,rb_handle *out,void *ctx) {
    math_op *op=ctx;
    rb_handle error,math;
    double x,y=0,z;
    int base=op->unary==log && argc==2;
    (void)self;
    if (argc!=(op->binary || base ? 2u : 1u)) {
        TRY(rb_get_constant(sc,NULL,"ArgumentError",&error));
        return rb_raise(sc,error,"wrong number of arguments");
    }
    TRY(rb_get_number(sc,args[0],&x));
    if (argc==2) { TRY(rb_get_number(sc,args[1],&y)); }
    if ((op->unary==sqrt && x<0) ||
        ((op->unary==log || op->unary==log2 || op->unary==log10) && (x<0 || (base && y<0))) ||
        ((op->unary==asin || op->unary==acos) && fabs(x)>1)) {
        TRY(rb_get_constant(sc,NULL,"Math",&math));
        TRY(rb_get_constant(sc,&math,"DomainError",&error));
        return rb_raise(sc,error,"Numerical argument is out of domain");
    }
    z=op->unary ? op->unary(x) : op->binary(x,y);
    return rb_make_float(sc,base ? z/log(y) : z,out);
}
rb_status rb_math_init(rb_handle_scope *sc) {
    rb_handle math,value,parent; size_t i;
    TRY(rb_define_module(sc,NULL,"Math",&math));
    TRY(rb_get_constant(sc,NULL,"StandardError",&parent));
    TRY(rb_define_class(sc,&math,"DomainError",&parent,&value));
    TRY(rb_make_float(sc,3.14159265358979323846,&value));
    TRY(rb_define_constant(sc,&math,"PI",value));
    TRY(rb_make_float(sc,2.71828182845904523536,&value));
    TRY(rb_define_constant(sc,&math,"E",value));
    for (i=0;i<sizeof(ops)/sizeof(*ops);++i) {
        TRY(rb_define_module_function(sc,math,ops[i].name,math_call,&ops[i]));
    }
    return RB_OK;
}
