#include "rb_internal.h"

/* This frontend's identifier grammar is ASCII, independent of host LC_CTYPE. */
static int upper(unsigned char c) { return c>='A' && c<='Z'; }
static int alpha(unsigned char c) { return upper(c) || (c>='a' && c<='z'); }
static int digit(unsigned char c) { return c>='0' && c<='9'; }

enum { T_EOF = 256, T_ID, T_INT, T_STRING, T_SYMBOL, T_FLOAT,
       T_EQ, T_NE, T_LE, T_GE, T_SHL, T_AND, T_OR, T_ARROW, T_MATCH, T_CASE_EQ, T_EXCEPTION, T_SCOPE, T_LAMBDA,
       T_LABEL, T_DSTAR, T_FORWARD, T_QUOTED_LABEL, T_OP_ASSIGN, T_SHR, T_RANGE, T_CMP, T_QUOTED_SYMBOL, T_IVAR, T_GLOBAL };
enum { P_RANGE=1, P_OR, P_AND, P_EQUAL, P_ORDER, P_BIT_OR, P_BIT_AND, P_SHIFT, P_ADD, P_MULTIPLY, P_POWER };
typedef struct parser {
    rb_state *s;
    rb_handle_scope roots;
    const char *source;
    size_t size, position, start, length, heredoc_line, heredoc_end;
    size_t *error_offset;
    int token, quote, frozen_strings;
    unsigned depth;
    rb_status status;
    uint64_t integer;
    rb_value filename; int64_t first_line; size_t line_cursor; uint32_t line_delta;
} parser;
typedef struct query_entry {uint32_t first,pad,guard,op_pc,check_pc,deps,kind; const char *description;} query_entry;
typedef struct query_link {uint32_t value,next;} query_link;
typedef struct query_list {uint32_t first,last;} query_list;
typedef struct query {query_entry *entries; query_link *links; uint32_t base,capacity,miss,used,empty,truth;} query;
enum { Q_CALL=1, Q_IMPLICIT=2, Q_HASH=4, Q_COMPOUND=8 };
typedef struct compiler {
    parser *p;
    struct compiler *outer;
    rb_binding *binding;
    rb_code *code;
    query *query;
    uint32_t *constant_index, index_size;
    uint32_t last_line,file_index;
    uint32_t temps, handler, retry, loop, truth_reg, shadow_start;
    int condition, void_value, block_body, free_redo, effects, truth_value, command, bar_header, has_query;
} compiler;
enum { CATCH_EFFECT=1, FREE_EFFECT=2 }; /* a suffix loop can claim the latter */
#define TEMP UINT32_C(0x80000000)
_Static_assert(sizeof(rb_class_site) == sizeof(rb_site), "metadata record layout");

static void error(parser *p, const char *message) {
    if (p->status != RB_OK) return;
    if (p->error_offset) *p->error_offset=p->start;
    p->status = rb_fail(p->s, RB_CORE_SYNTAX_ERROR, message);
}
static int word(parser *p, const char *s) {
    return p->token == T_ID && strlen(s) == p->length && !memcmp(p->source + p->start, s, p->length);
}
static int keyword(parser *p) {
    static const char words[]="BEGIN\0END\0__ENCODING__\0__FILE__\0__LINE__\0alias\0and\0"
        "begin\0break\0case\0class\0def\0defined?\0do\0else\0elsif\0end\0ensure\0false\0for\0"
        "if\0in\0module\0next\0nil\0not\0or\0redo\0rescue\0retry\0return\0self\0super\0then\0true\0"
        "undef\0unless\0until\0when\0while\0yield";
    const char *w; size_t n;
    if (p->token!=T_ID) return 0;
    for (w=words;w<words+sizeof(words);w+=n+1) {
        n=strlen(w); if (p->length==n && !memcmp(p->source+p->start,w,n)) return 1;
    }
    return 0;
}
static int method_suffix(parser *p) {
    char last = p->source[p->start + p->length - 1];
    return last == '?' || last == '!';
}
static int local_name(parser *p) {
    return p->token == T_ID && !upper(p->source[p->start]) &&
           !method_suffix(p) && !keyword(p);
}
static int parameter_name(parser *p) {
    return local_name(p) && !(p->length==2 && p->source[p->start]=='_' &&
        p->source[p->start+1]>='1' && p->source[p->start+1]<='9');
}
static int statement_end(parser *p) {
    return p->token == ';' || p->token == T_EOF || p->token == '}' ||
           word(p, "end") || word(p, "ensure") || word(p, "else") || word(p, "elsif") || word(p, "rescue") || word(p,"when");
}
static size_t identifier_end(parser *p, size_t i) {
    const char *s = p->source;
    while (i < p->size && (alpha(s[i]) || digit(s[i]) || s[i] == '_')) ++i;
    /* In n!=1 the bang starts an operator, not a local named "n!". */
    if (i < p->size && (s[i] == '?' || s[i] == '!') &&
        !(s[i] == '!' && i + 1 < p->size && s[i+1] == '=')) ++i;
    return i;
}
static size_t digits_end(parser *p, size_t i) {
    const char *s=p->source;
    while (i<p->size && (digit(s[i]) || s[i]=='_')) {
        if (s[i]=='_' && (!i || !digit(s[i-1]) ||
            i+1==p->size || !digit(s[i+1]))) error(p,"invalid numeric separator");
        ++i;
    }
    return i;
}
static unsigned integer_digit(unsigned char c) {
    if (digit(c)) return c-'0';
    c|=32;
    return c>='a' && c<='f' ? (unsigned)(c-'a'+10) : 16u;
}
static unsigned radix_prefix(unsigned char c) {
    switch (c|32) {
    case 'x': return 16;
    case 'b': return 2;
    case 'o': return 8;
    case 'd': return 10;
    default: return 0;
    }
}
/* Locate the closing delimiter without interpreting tokens inside #{...} as
 * outer string text. Nested strings and brace groups share a depth bound. */
static size_t delimiter(parser *p,size_t i,int close,unsigned depth) {
    const char *s=p->source;
    if (depth>=64) { error(p,"string nesting limit exceeded"); return p->size; }
    while (i<p->size) {
        int ch=(unsigned char)s[i++];
        if (ch==close) return i;
        if (ch=='\\' && i<p->size) ++i;
        else if (close=='"' && ch=='#' && i<p->size && s[i]=='{') i=delimiter(p,i+1,'}',depth+1);
        else if (close=='}') {
            if (ch=='"' || ch=='\'') i=delimiter(p,i,ch,depth+1);
            else if (ch=='{') i=delimiter(p,i,'}',depth+1);
            else if (ch=='/' && i>=2 && (s[i-2]=='(' || s[i-2]==',')) i=delimiter(p,i,'/',depth+1);
            else if (ch=='#') while (i<p->size && s[i]!='\n') ++i;
        }
    }
    error(p,"unterminated string or interpolation"); return i;
}
static void next(parser *p) {
    const char *s = p->source;
    size_t i = p->position;
    while (i < p->size && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '#')) {
        if (s[i] == '#') while (i < p->size && s[i] != '\n') ++i;
        else ++i;
    }
    p->start = i; p->length = 1;
    if (i == p->size) { p->token = T_EOF; return; }
    p->token = (unsigned char)s[i++];
    if (p->token == '\n') p->token = ';';
    else if (alpha(s[p->start]) || s[p->start] == '_') {
        i = identifier_end(p, i);
        p->token = T_ID;
        if (i<p->size && s[i]==':' && (i+1==p->size || s[i+1]!=':')) { ++i; p->token=T_LABEL; }
    } else if (p->token=='$' && i<p->size && (digit(s[i]) || s[i]=='&' || s[i]=='\'' || s[i]==':' || s[i]=='"')) {
        ++i; p->token=T_GLOBAL;
    } else if (p->token=='$' && i<p->size && (alpha(s[i]) || s[i]=='_')) {
        do { ++i; } while (i<p->size && (alpha(s[i]) || digit(s[i]) || s[i]=='_'));
        p->token=T_GLOBAL;
    } else if (p->token=='@' && i<p->size && (alpha(s[i]) || s[i]=='_')) {
        do { ++i; } while (i<p->size && (alpha(s[i]) || digit(s[i]) || s[i]=='_'));
        p->token=T_IVAR;
    } else if (p->token==':' && i+1<p->size && s[i]=='@' && (alpha(s[i+1]) || s[i+1]=='_')) {
        i=identifier_end(p,i+2); p->token=T_SYMBOL;
    } else if (p->token == ':' && i < p->size &&
               (alpha(s[i]) || s[i] == '_')) {
        i = identifier_end(p, i + 1);
        p->token = T_SYMBOL;
    } else if (digit(s[p->start])) {
        uint64_t n=0; size_t j=p->start;
        unsigned radix=s[j]=='0' && i<p->size ? radix_prefix(s[i]) : 0;
        p->token=T_INT;
        if (radix) {
            j=++i;
            while (i<p->size && (integer_digit(s[i])<16 || s[i]=='_')) {
                if (s[i]=='_' && (i==j || s[i-1]=='_' || i+1==p->size ||
                                  integer_digit(s[i+1])>=radix)) error(p,"invalid numeric separator");
                ++i;
            }
            if (i==j) error(p,"integer digits expected after base prefix");
        } else {
            radix=s[j]=='0' ? 8u : 10u;
            i=digits_end(p,i);
            if (i+1<p->size && s[i]=='.' && digit(s[i+1])) {
                p->token=T_FLOAT; i=digits_end(p,i+1);
            }
            if (i<p->size && (s[i]=='e' || s[i]=='E')) {
                p->token=T_FLOAT; ++i;
                if (i<p->size && (s[i]=='+' || s[i]=='-')) ++i;
                if (i==p->size || !digit(s[i])) error(p,"exponent digits expected");
                i=digits_end(p,i);
            }
        }
        if (p->token==T_INT) for (;j<i;++j) if (s[j]!='_') {
            unsigned d=integer_digit(s[j]);
            if (d>=radix) { error(p,radix==8 ? "invalid octal digit" : "invalid integer digit"); break; }
            if (n>(UINT64_MAX-d)/radix) { error(p,"integer literal exceeds current frontend range"); break; }
            n=n*radix+d;
        }
        p->integer=n;
    } else if (p->token == '\'' || p->token == '"' || (p->token==':' && i<p->size && (s[i]=='\'' || s[i]=='"'))) {
        int symbol=p->token==':'; p->quote=symbol ? s[i++] : p->token;
        i=delimiter(p,i,p->quote,0);
        p->token = symbol ? T_QUOTED_SYMBOL : T_STRING;
        if (!symbol && i<p->size && s[i]==':' && (i+1==p->size || s[i+1]!=':')) { ++i; p->token=T_QUOTED_LABEL; }
    } else if (p->token=='.' && i+1<p->size && s[i]=='.' && s[i+1]=='.') { i+=2; p->token=T_FORWARD;
    } else if (p->token=='.' && i<p->size && s[i]=='.') { ++i; p->token=T_RANGE;
    } else if (p->token=='*' && i<p->size && s[i]=='*') { ++i; p->token=T_DSTAR;
    } else if (p->token=='>' && i<p->size && s[i]=='>') { ++i; p->token=T_SHR;
    } else if (p->token=='<' && i+1<p->size && s[i]=='=' && s[i+1]=='>') { i+=2; p->token=T_CMP;
    } else if (p->token == '-' && i < p->size && s[i] == '>') { ++i; p->token = T_LAMBDA;
    } else if (p->token == ':' && i < p->size && s[i] == ':') { ++i; p->token = T_SCOPE;
    } else if (p->token==':' && i<p->size && memchr("+-*/%&|^~<>=![]",s[i],sizeof("+-*/%&|^~<>=![]")-1)) {
        static const char operators[][4]={"[]=","===","<=>","[]","**","<<",">>","<=",">=","==","!=","=~","!~","+@","-@"};
        size_t j,n=1;
        for (j=0;j<sizeof(operators)/sizeof(*operators);++j) {
            size_t length=strlen(operators[j]);
            if (length<=p->size-i && !memcmp(s+i,operators[j],length)) { n=length; break; }
        }
        i+=n; p->token=T_SYMBOL;
    } else if (p->token == '$' && i < p->size && s[i] == '!') { ++i; p->token = T_EXCEPTION;
    } else if (p->token == '=' && i+1 < p->size && s[i] == '=' && s[i+1] == '=') {
        i += 2; p->token = T_CASE_EQ;
    } else if (i < p->size) {
        static const char pairs[][3] = {"==", "!=", "<=", ">=", "<<", "&&", "||", "=>", "=~"};
        unsigned j;
        for (j = 0; j < sizeof(pairs)/sizeof(pairs[0]); ++j)
            if (s[p->start] == pairs[j][0] && s[i] == pairs[j][1]) {
                p->token = T_EQ + (int)j; ++i; break;
            }
    }
    if (i<p->size && s[i]=='=' && (p->token==T_SHL || p->token==T_SHR || p->token==T_DSTAR ||
        p->token==T_AND || p->token==T_OR || (p->token>0 && p->token<128 && strchr("+-*/%&|^",p->token)))) {
        ++i; p->token=T_OP_ASSIGN;
    }
    p->length = i - p->start; p->position = i;
    if (p->heredoc_end && p->start==p->heredoc_line && s[p->start]=='\n') {
        p->position=p->heredoc_end; p->heredoc_end=0;
    }
}
static int peek_token(parser *p) {
    parser peek = *p;
    next(&peek);
    /* Lexing can construct a SyntaxError, including failing that allocation. */
    if (peek.status != RB_OK) p->status = peek.status;
    return peek.token;
}
static int block_here(compiler *c) {
    return c->p->token=='{' || (!c->condition && word(c->p,"do"));
}
static int take(parser *p, int t) { if (p->token == t) { next(p); return 1; } return 0; }
static void expect(parser *p, int t) { if (!take(p, t)) error(p, "unexpected token"); }
static void newlines(parser *p) {
    while (p->token == ';' && p->source[p->start] == '\n') next(p);
}
static int operator_precedence(int token) {
    switch (token) {
    case T_FORWARD: case T_RANGE: return P_RANGE;
    case T_OR: return P_OR;
    case T_AND: return P_AND;
    case T_MATCH: case T_EQ: case T_NE: case T_CASE_EQ: case T_CMP: return P_EQUAL;
    case '<': case '>': case T_LE: case T_GE: return P_ORDER;
    case '|': case '^': return P_BIT_OR;
    case '&': return P_BIT_AND;
    case T_SHL: case T_SHR: return P_SHIFT;
    case '+': case '-': return P_ADD;
    case '*': case '/': case '%': return P_MULTIPLY;
    case T_DSTAR: return P_POWER;
    default: return 0;
    }
}
static int grow(compiler *c, void **data, size_t count, size_t stride) {
    void *p;
    if (c->p->status != RB_OK) return 0;
    if (count >= UINT32_MAX / stride) { c->p->status = RB_LIMIT; return 0; }
    if (rb_code_capacity(count)==rb_code_capacity(count+1)) return 1;
    p = rb_mem(c->p->s, *data, rb_code_capacity(count)*stride, rb_code_capacity(count+1)*stride);
    if (!p) { c->p->status = RB_OOM; return 0; }
    *data = p; return 1;
}
static uint32_t append_value(compiler *c,rb_value **values,uint32_t *count,rb_value v) {
    void *p=*values; uint32_t n=*count;
    if (c->p->status != RB_OK) return n;
    if (v == RB_UNDEF) { c->p->status = RB_OOM; return 0; }
    if (grow(c, &p, n, 8)) {
        *values=p; rb_gc_store(c->p->s,&c->code->h,&(*values)[n],v); ++*count;
    }
    return n;
}
/* Small pools need no auxiliary allocation. Larger ones index exact immediate
 * bits, including the sign of zero. Heap literals keep their own identity. */
static uint32_t *constant_slot(compiler *c,rb_value v) {
    uint32_t mask=c->index_size-1;
    uint32_t i=(uint32_t)(((v^(v>>32))*UINT64_C(0x9e3779b97f4a7c15))>>32)&mask;
    while (c->constant_index[i] && c->code->constants[c->constant_index[i]-1]!=v) i=(i+1)&mask;
    return c->constant_index+i;
}
static uint32_t constant(compiler *c,rb_value v) {
    rb_code *b=c->code; uint32_t i,n=b->constant_count;
    if (c->p->status!=RB_OK) return 0;
    if (!rb_is_heap(v) && v!=RB_UNDEF) {
        if (n<32) {
            for (i=0;i<n;++i) if (b->constants[i]==v) return i;
        } else {
            uint32_t *slot;
            if (n>=c->index_size/2) {
                uint32_t size=(uint32_t)rb_code_capacity(n+1)*2;
                slot=rb_mem(c->p->s,c->constant_index,c->index_size*sizeof(*slot),size*sizeof(*slot));
                if (!slot) { c->p->status=RB_OOM; return 0; }
                c->constant_index=slot; c->index_size=size; memset(slot,0,size*sizeof(*slot));
                for (i=0;i<n;++i) if (!rb_is_heap(b->constants[i])) *constant_slot(c,b->constants[i])=i+1;
            }
            slot=constant_slot(c,v);
            if (*slot) return *slot-1;
            *slot=n+1;
        }
    }
    return append_value(c,&b->constants,&b->constant_count,v);
}
static uint32_t temporaries(compiler *c, uint32_t count) {
    uint32_t base = c->temps;
    if (c->p->status != RB_OK) return TEMP;
    if (count > (1u<<20) - base) { c->p->status=RB_LIMIT; return TEMP; }
    c->temps += count;
    return TEMP | base;
}
static uint32_t temp(compiler *c) { return temporaries(c, 1); }
static uint32_t emit(compiler *c, unsigned op, uint32_t a, uint32_t b, uint32_t d) {
    rb_code *code = c->code;
    uint32_t n = code->word_count;
    void *p;
    if (c->p->status != RB_OK) return n;
    if (n >= (1u<<22)) { c->p->status=RB_LIMIT; return n; }
    p = rb_code_capacity(n)==rb_code_capacity((size_t)n+4) ? code->words :
        rb_mem(c->p->s,code->words,rb_code_capacity(n)*4,rb_code_capacity((size_t)n+4)*4);
    if (!p) { c->p->status = RB_OOM; return n; }
    code->words = p; code->word_count += 4;
    code->words[n] = op; code->words[n+1] = a; code->words[n+2] = b; code->words[n+3] = d;
    return n;
}
static void jump_target(compiler *c, uint32_t pc, uint32_t target) {
    if (c->p->status == RB_OK) c->code->words[pc+2] = target;
}
static uint32_t metadata(compiler *c, const void *record) {
    rb_code *b = c->code;
    uint32_t offset = b->metadata_bytes;
    void *p;
    if (c->p->status != RB_OK) return offset;
    if (offset > UINT32_MAX - sizeof(rb_site)) { c->p->status = RB_LIMIT; return offset; }
    p = rb_code_capacity(offset)==rb_code_capacity((size_t)offset+sizeof(rb_site)) ? b->metadata :
        rb_mem(c->p->s,b->metadata,rb_code_capacity(offset),rb_code_capacity((size_t)offset+sizeof(rb_site)));
    if (!p) { c->p->status = RB_OOM; return offset; }
    b->metadata = p; b->metadata_bytes += (uint32_t)sizeof(rb_site);
    memcpy(b->metadata + offset, record, sizeof(rb_site));
    return offset;
}
static uint32_t literal(compiler *c, rb_value value) {
    uint32_t r = temp(c); emit(c, OP_CONST, r, constant(c, value), 0); return r;
}
static void source_location(compiler *c) {
    parser *p=c->p; uint32_t delta; int64_t line; uint64_t bits; rb_site map;
    if (p->status!=RB_OK) return;
    if (p->start<p->line_cursor) {p->line_cursor=0;p->line_delta=0;}
    while (p->line_cursor<p->start) p->line_delta+=p->source[p->line_cursor++]=='\n';
    delta=p->line_delta;
    if (delta==c->last_line && (c->code->linemap_offset || (p->filename==RB_NIL && p->first_line==1))) return;
    if (p->first_line>INT64_MAX-delta) {p->status=RB_LIMIT;return;}
    if (p->filename!=RB_NIL && !c->file_index) {
        c->file_index=constant(c,p->filename)+1; if (c->file_index>RB_LINE_FILE) {p->status=RB_LIMIT;return;}
    }
    line=p->first_line+delta; bits=(uint64_t)line; map=(rb_site){c->code->word_count,(uint32_t)bits,(uint32_t)(bits>>32),RB_META_LINE|c->file_index};
    uint32_t pos=metadata(c,&map); if (!c->code->linemap_offset) c->code->linemap_offset=pos+1;
    c->last_line=delta;
}
static void move_locations(rb_code *b,uint32_t start,uint32_t cut,uint32_t split,uint32_t before,uint32_t after) {
    uint32_t i; if (!b->linemap_offset) return;
    for (i=b->linemap_offset-1;i<b->metadata_bytes;i+=sizeof(rb_site)) {
        rb_site m; memcpy(&m,b->metadata+i,sizeof(m));
        if ((m.flags & ~RB_LINE_FILE)==RB_META_LINE && m.selector>=start && m.selector<split) {
            m.selector+=m.selector<cut ? before : after; memcpy(b->metadata+i,&m,sizeof(m));
        }
    }
}
static rb_value name(parser *p) {
    rb_value symbol;
    if (p->status != RB_OK) return RB_UNDEF;
    symbol = rb_intern(p->s, p->source + p->start, p->length);
    if (symbol == RB_UNDEF) p->status = RB_OOM;
    return symbol;
}
static uint32_t setter_symbol(compiler *c) {
    parser *p=c->p; size_t n=p->length; rb_value symbol; char *text;
    if (p->status!=RB_OK) return 0;
    text=rb_mem(p->s,NULL,0,n+1);
    if (!text) { p->status=RB_OOM; return 0; }
    memcpy(text,p->source+p->start,n); text[n]='=';
    symbol=rb_intern(p->s,text,n+1); rb_mem(p->s,text,n+1,0);
    return constant(c,symbol);
}
static uint32_t setter_name(compiler *c) {
    uint32_t k=setter_symbol(c); next(c->p); expect(c->p,'='); return k;
}
static uint32_t method_name(compiler *c) {
    parser *p = c->p;
    uint32_t selector;
    if (p->token==T_ID && !method_suffix(p) && p->position<p->size &&
        p->source[p->position]=='=' && peek_token(p)=='=') return setter_name(c);
    if ((p->token=='+' || p->token=='-') && peek_token(p)=='@') {
        const char *unary=p->token=='+' ? "+@" : "-@";
        next(p); next(p); return constant(c,rb_intern(p->s,unary,2));
    }
    if (take(p, '[')) {
        expect(p, ']');
        if (take(p, '=')) return constant(c, p->status == RB_OK ? rb_intern(p->s, "[]=", 3) : RB_UNDEF);
        return constant(c, p->status == RB_OK ? rb_intern(p->s, "[]", 2) : RB_UNDEF);
    }
    if (p->token != T_ID && p->token!='!' && p->token!='~' && operator_precedence(p->token) < P_EQUAL)
        error(p, "method name expected");
    selector = constant(c, name(p)); next(p); return selector;
}
static uint32_t local_add(compiler *c, rb_value symbol) {
    rb_code *b = c->code;
    uint32_t i=rb_local_index(b,symbol,0);
    if (i<b->local_count) return i;
    return append_value(c,&b->local_names,&b->local_count,symbol);
}
/* Each formal has its own argument slot, even when Ruby permits the name
 * to repeat. Only declarations after ';' shadow the lexical first match. */
static uint32_t declare_local(compiler *c, uint32_t *first) {
    parser *p=c->p; rb_code *b=c->code; rb_value symbol=name(p); uint32_t slot=rb_local_index(b,symbol,0);
    if (slot<b->local_count && p->source[p->start]!='_') error(p,"duplicate parameter name");
    if (first) { *first=slot; slot=b->local_count; }
    else slot=rb_local_index(b,symbol,c->shadow_start);
    if (slot==b->local_count) slot=append_value(c,&b->local_names,&b->local_count,symbol);
    next(p); return slot;
}
static int local_find(compiler *c, rb_value symbol, uint32_t *depth, uint32_t *index) {
    compiler *at = c;
    uint32_t d = 0, i;
    while (at) {
        rb_code *b=at->code;
        i=rb_local_index(b,symbol,at->shadow_start);
        if (i==b->local_count && at->shadow_start) i=rb_local_index(b,symbol,0);
        if (i<b->local_count) { *depth=d; *index=i; return 1; }
        if (at->binding) {
            rb_env *e;
            for (e = at->binding->env; e; e = e->outer) {
                ++d;
                /* A Binding exposes the last homonym of the nearest captured scope. */
                for (i=e->nlocal;i;--i) if (e->code->local_names[i-1]==symbol) {
                    *depth = d; *index = i-1; return 1;
                }
            }
            break;
        }
        at = at->outer; ++d;
    }
    return 0;
}
/* A for callback has a real frame but no Ruby local scope of its own. */
static void local_target(compiler *c,rb_value symbol,uint32_t *depth,uint32_t *index) {
    if (local_find(c,symbol,depth,index)) return;
    *depth=0;
    while (c->code->flags & C_FOR) { c=c->outer; ++*depth; }
    *index=local_add(c,symbol);
}
static uint32_t expression(compiler *c, int precedence);
static uint32_t parsed_expression(compiler *c, int precedence);
static uint32_t statement(compiler *c);
static uint32_t definition(compiler *c);
static uint32_t sequence(compiler *c, int brace);
static uint32_t conditional(compiler *c);
static uint32_t case_expression(compiler *c);
static uint32_t rescue_modifier(compiler *c,uint32_t start,uint32_t first,uint32_t body);
static uint32_t protected_body(compiler *c);
static uint32_t block_clauses(compiler *c,uint32_t start,uint32_t first,uint32_t body);
static uint32_t prefix_loop(compiler *c);
static int loop_word(parser *p) { return word(p,"while") || word(p,"until"); }
static int guard_word(parser *p) { return word(p,"if") || word(p,"unless"); }

static int control_context(compiler *c, unsigned scope) {
    for (; c; c = c->outer) {
        /* Separate eval never inherits a block's break/next syntax context.
         * Its captured method/yield home is still validated at invocation. */
        if (c->code->flags & scope) return 1;
        if (c->binding) return scope!=C_PROC;
    }
    return 0;
}

static rb_code *new_code(parser *p) {
    rb_handle handle;
    rb_code *code;
    rb_status status;
    if (p->status != RB_OK) return NULL;
    code = (rb_code *)rb_object_new(p->s, RB_T_CODE, sizeof(*code), RB_CORE_COUNT);
    if (!code) { p->status = RB_OOM; return NULL; }
    code->flags=C_SPARE_MASK;
    status = rb_handle_push(&p->roots, rb_heap_value(code), &handle);
    if (status != RB_OK) { p->status = status; return NULL; }
    return code;
}
/* A partial seal remains a valid owner if a later shrink is denied. */
static void *seal_buffer(compiler *c, void *data, size_t count, size_t stride, unsigned flag) {
    size_t capacity=rb_code_capacity(count); void *p;
    if (c->p->status!=RB_OK) return data;
    if (capacity!=count) {
        p=rb_mem(c->p->s,data,capacity*stride,count*stride);
        if (!p) { c->p->status=RB_OOM; return data; }
        data=p;
    }
    c->code->flags&=~flag;
    return data;
}
static unsigned register_mask(unsigned op,uint32_t d) {
    unsigned mask=1u;
    if (op == OP_ENTER || op == OP_END_ENSURE || op == OP_JUMP ||
        op == OP_RESCUE_ELSE || op == OP_RESCUE_BODY || op == OP_RERAISE || op == OP_RETRY ||
        op == OP_LOOP_ENTER || op == OP_LOOP_LEAVE ||
        (op == OP_LOOP_CONTROL && d == RB_X_LOOP_REDO)) mask = 0;
    else if (op == OP_LEAVE) mask = 6u;
    else if (op == OP_RESCUE_MATCH) mask = 7u;
    else if (op == OP_MOVE || op == OP_SEND || op == OP_ARRAY || op == OP_CONSTANT_AT ||
             op==OP_STRINGIFY || op==OP_TEXT_JOIN || op==OP_INTERN_TEXT || op==OP_RANGE || op==OP_RANGE_COMPARE || op==OP_CASE_NEXT || op==OP_PART || op==OP_PROBE ||
             op==OP_ARG_CONVERT || op==OP_ARG_CHECK || op==OP_ARG_APPEND || op==OP_KEY_MERGE) mask = 3u;
    return mask;
}
/* Only a direct text literal has a private constant here. An assignment,
 * interpolation or local read must keep its own value and identity. */
static int freeze_text(compiler *c, uint32_t end, uint32_t reg) {
    rb_code *b=c->code; rb_state *s=c->p->s;
    uint32_t *w=b->words; rb_value v; const rb_string *text;
    if (end<4 || w[end-4]!=OP_CONST || w[end-3]!=reg) return 0;
    v=b->constants[w[end-2]];
    if (!rb_type(v,RB_T_STRING) || (rb_header_of(v)->flags&RB_OBJ_FROZEN)) return 0;
    text=(const rb_string *)rb_header_of(v);
    v=rb_frozen_string(s,text,rb_hash_string_code(text));
    if (v==RB_UNDEF) { c->p->status=RB_OOM; return 0; }
    rb_gc_store(s,&b->h,&b->constants[w[end-2]],v);
    return 1;
}
#include "rb_operands.inc"
static void finish(compiler *c,uint32_t body_pc) {
    uint32_t i, j;
    rb_code *b = c->code;
    if (c->constant_index) rb_mem(c->p->s,c->constant_index,c->index_size*sizeof(uint32_t),0);
    if (c->p->status != RB_OK) return;
    /* Relocate registers only: handler IDs, metadata offsets and word PCs are
     * not registers, including the temporary fixup links in jump operands. */
    for (i = 0; i < b->word_count; i += 4) {
        unsigned op = b->words[i], mask;
        /* A suffix on an enclosing statement can claim a transfer after its
         * body has been parsed. Check only transfers still unbound here. */
        if (op==OP_LOOP_CONTROL && b->words[i+2]==RB_NO_INDEX) {
            if ((b->flags & C_PROC) && i>=body_pc) { b->words[i+2]=body_pc; b->words[i+3]=RB_X_REDO; }
            else {
                b->words[i]=op=OP_OUTER_REDO; b->words[i+2]=b->words[i+3]=0; c->free_redo=1;
            }
        } else if ((op==OP_BREAK || op==OP_NEXT) && !control_context(c,C_PROC)) {
            error(c->p,"control outside a loop or block"); return;
        }
        mask=register_mask(op,b->words[i+3]);
        for (j = 0; j < 3; ++j) if ((mask & (1u << j)) && (b->words[i+j+1] & TEMP))
            b->words[i+j+1] = b->local_count + (b->words[i+j+1] & ~TEMP);
    }
    if (c->effects) b->h.flags|=RB_CODE_REDO_CATCH;
    for (i = 0; i < b->handler_count; ++i)
        if (b->handlers[i].value_slot & TEMP)
            b->handlers[i].value_slot = b->local_count + (b->handlers[i].value_slot & ~TEMP);
    for (i = 0; i < b->metadata_bytes; i += sizeof(rb_site)) {
        rb_site site;
        memcpy(&site, b->metadata + i, sizeof(site));
        if (site.flags & RB_META_CLASS) {
            rb_class_site klass;
            memcpy(&klass, b->metadata + i, sizeof(klass));
            if (klass.flags & (RB_CLASS_SUPER | RB_CLASS_SINGLETON))
                klass.superclass = b->local_count + (klass.superclass & ~TEMP);
            memcpy(b->metadata + i, &klass, sizeof(klass));
        } else if (!(site.flags & (RB_META_PARAMETER|RB_META_LINE))) {
            site.args = b->local_count + (site.args & ~TEMP);
            memcpy(b->metadata + i, &site, sizeof(site));
        }
    }
    b->register_count = b->local_count + c->temps;
    /* Plain |k,v| blocks have one fixed scratch slot before the body.
     * Keep mapped parameters and suspendable argument programs untouched. */
    if (b->word_count>=16 && !c->has_query && (b->words[0]==OP_CONST ||
        (b->words[0]==OP_DECOMPOSE && !(b->flags&C_ARGMAP) && (b->flags&0xffffu)>1 &&
         !b->handler_count && !(b->h.flags&RB_CODE_REDO_CATCH) &&
         b->words[4]==OP_CONST && !(c->p->s->flags&RB_PORTABLE_CODE)))) {
        c->p->status=fold_operands(c);
        if (c->p->status!=RB_OK) return;
    }
    c->p->status=rb_code_seal(c->p->s,b,RB_SEAL_SOURCE);
    if (b->flags & C_SPARE_WORDS) b->words=seal_buffer(c,b->words,b->word_count,4,C_SPARE_WORDS);
    b->constants=seal_buffer(c,b->constants,b->constant_count,8,C_SPARE_CONSTANTS);
    b->local_names=seal_buffer(c,b->local_names,b->local_count,8,C_SPARE_LOCALS);
    b->handlers=seal_buffer(c,b->handlers,b->handler_count,sizeof(rb_handler),C_SPARE_HANDLERS);
    b->metadata=seal_buffer(c,b->metadata,b->metadata_bytes,1,C_SPARE_METADATA);
}
static rb_code *child_scope(compiler *c,compiler *parent,unsigned flags) {
    memset(c,0,sizeof(*c)); c->p=parent->p; c->handler=c->retry=c->loop=RB_NO_INDEX;
    c->outer=(flags & C_PROC) ? parent : NULL; c->code=new_code(c->p);
    if (c->code) c->code->flags|=flags;
    return c->code;
}
static rb_code *child_body(compiler *c,int brace,compiler *redo_parent) {
    parser *p=c->p; uint32_t start=c->code->word_count,first=c->code->handler_count,result;
    c->block_body=(c->code->flags & C_PROC)!=0; result=sequence(c,brace);
    if (brace) expect(p,'}');
    else if (!(c->code->flags & C_FOR) && (word(p,"rescue") || word(p,"ensure")))
        result=block_clauses(c,start,first,result);
    else if (word(p,"end")) next(p); else error(p,"end expected");
    emit(c,OP_FINISH,result,0,0); finish(c,start);
    /* Control permission crosses named class scopes, independently of locals.
     * A parent's suffix loop may not have been read yet. */
    if (redo_parent) {
        if (c->effects) redo_parent->effects|=CATCH_EFFECT;
        if (!redo_parent->block_body && redo_parent->loop==RB_NO_INDEX) redo_parent->free_redo|=c->free_redo;
    } else if (c->free_redo) error(p,"redo outside a loop or block");
    return c->code;
}
/* A default has already classified each read/write as local, outer or send.
 * A later ';' can change which slot that SAME scope name denotes, including
 * inside a closure compiled in the default. Never change the lexical depth.
 * Only a changed, already packed child needs a new buffer. */
static rb_status header_shadows(compiler *c,rb_code *b,uint32_t depth) {
    uint32_t pc,i,keyword_end=0; int repack=0; rb_status status;
    for (pc=0;pc<b->word_count;pc+=4) {
        uint32_t op=rb_code_word(b,pc),old,slot;
        if (!depth && op==OP_KEY_DEFAULT) keyword_end=rb_code_word(b,pc+2);
        if ((op!=OP_GET && op!=OP_SET) || rb_code_word(b,pc+2)!=depth || pc+4==keyword_end) continue;
        old=rb_code_word(b,pc+3); if (old>=c->shadow_start) continue;
        slot=rb_local_index(c->code,c->code->local_names[old],c->shadow_start);
        if (slot==c->code->local_count) continue;
        if (b->flags & C_WORD_MASK) {
            void *old_words=b->words; size_t old_bytes=rb_code_bytes(b);
            uint32_t *words=rb_mem(c->p->s,NULL,0,(size_t)b->word_count*4);
            if (!words) return RB_OOM;
            for (i=0;i<b->word_count;++i) words[i]=rb_code_word(b,i);
            b->words=words; b->flags&=~C_WORD_MASK; repack=1;
            rb_mem(c->p->s,old_words,old_bytes,0);
        }
        b->words[pc+3]=slot;
    }
    if (repack && (status=rb_code_seal(c->p->s,b,RB_SEAL_SOURCE))!=RB_OK) return status;
    for (i=0;i<b->constant_count;++i) if (rb_type(b->constants[i],RB_T_CODE)) {
        rb_code *child=(rb_code *)rb_header_of(b->constants[i]);
        if ((child->flags & C_PROC) && (status=header_shadows(c,child,depth+1))!=RB_OK) return status;
    }
    return RB_OK;
}
/* Prefix an already compiled interval. Handler IDs stay stable; only absolute
 * PCs in this interval (including its old end) move by one instruction. */
static void prefix_word(compiler *c,uint32_t start,uint32_t first,uint32_t op,uint32_t a) {
    rb_code *b=c->code; uint32_t cut=b->word_count,i;
    emit(c,op,a,0,0); if (c->p->status!=RB_OK) return;
    memmove(b->words+start+4,b->words+start,(cut-start)*sizeof(*b->words));
    b->words[start]=op; b->words[start+1]=a; b->words[start+2]=b->words[start+3]=0;
    for (i=start+4;i<=cut;i+=4) {
        uint32_t x=b->words[i];
        if (x==OP_BRANCH_FALSE || x==OP_BRANCH_TRUE || x==OP_JUMP || x==OP_DEFAULT || x==OP_KEY_DEFAULT) b->words[i+2]+=4;
    }
    for (i=first;i<b->handler_count;++i) {
        rb_handler *h=b->handlers+i; h->start_pc+=4; h->resume_pc+=4;
        if (h->entry_pc) h->entry_pc+=4;
        if (h->end_pc) h->end_pc+=4;
    }
    move_locations(b,start,cut,cut,4,4);
}
/* Preorder tree limited like other headers. Names are declared while parsing;
 * extraction runs after defaults and before the redo entry of the body. */
typedef struct pattern_node { uint32_t slot,end,rest,value; } pattern_node;
static void pattern_group(compiler *c,pattern_node *nodes,uint32_t *used,uint32_t root,unsigned depth) {
    parser *p=c->p; int rest=0; expect(p,'('); newlines(p);
    if (depth>=32) {error(p,"parameter pattern nesting limit");return;}
    do {
        uint32_t i=*used;
        if (i==RB_PARAMETER_LIMIT) {p->status=RB_LIMIT;return;}
        ++*used; nodes[i].rest=(uint32_t)take(p,'*'); nodes[i].slot=RB_NO_INDEX;
        if (nodes[i].rest && rest++) {error(p,"multiple rest targets");return;}
        if (!nodes[i].rest && p->token=='(') pattern_group(c,nodes,used,i,depth+1);
        else if (parameter_name(p)) nodes[i].slot=declare_local(c,NULL);
        else if (!nodes[i].rest) {error(p,"parameter pattern target expected");return;}
        nodes[i].end=*used; newlines(p);
        if (!take(p,',')) break;
        newlines(p);
    } while (p->status==RB_OK && p->token!=')');
    expect(p,')'); nodes[root].end=*used;
}
static void pattern_emit(compiler *c,pattern_node *nodes,uint32_t root,uint32_t input) {
    uint32_t end=nodes[root].end,i,pre=0,post=0,index=0,rest=0,ary=temp(c);
    emit(c,OP_ARG_CONVERT,ary,input,3); emit(c,OP_ARG_CHECK,ary,input,3);
    for (i=root+1;i<end;i=nodes[i].end) {if (nodes[i].rest) rest=1; else if (rest) ++post; else ++pre;}
    rest=0;
    for (i=root+1;i<end;i=nodes[i].end) {
        uint32_t mode=nodes[i].rest ? 1u : rest ? 2u : 0u;
        nodes[i].value=temp(c); emit(c,OP_PART,nodes[i].value,ary,mode|(pre<<2)|(post<<10)|(index<<18));
        if (nodes[i].rest) {rest=1;index=0;} else ++index;
    }
    for (i=root+1;i<end;i=nodes[i].end) {
        if (nodes[i].end>i+1) pattern_emit(c,nodes,i,nodes[i].value);
        else if (nodes[i].slot!=RB_NO_INDEX) emit(c,OP_SET,nodes[i].value,0,nodes[i].slot);
    }
}
static rb_code *nested(compiler *parent, unsigned flags, int brace, int redo_barrier) {
    parser *p = parent->p;
    compiler c;
    uint32_t count=0, optional=0, phase=RB_PARAM_PRE, i;
    rb_parameter params[RB_PARAMETER_LIMIT]; int mapped=0, rest=0, arrow=brace==2, header=0, end=0;
    pattern_node nodes[RB_PARAMETER_LIMIT]; uint32_t used=0;
    if (!child_scope(&c,parent,flags)) return NULL;
    if (!arrow && (flags & C_PROC) && take(p,T_OR)) { /* Empty block parameters. */ }
    else if (!arrow && (flags & C_PROC) && take(p,'|')) { header=1; end='|'; }
    else if (((flags & C_METHOD) || arrow) && take(p,'(')) { header=1; end=')'; }
    else if (arrow && p->token!='{' && !word(p,"do")) header=1;
    else if ((flags & C_METHOD) && p->token!=';' && p->token!=T_EOF) { header=1; end=';'; }
    if (header) {
        c.bar_header=end=='|';
        newlines(p);
        int trailing=0, shadows=(flags & C_PROC) && end; uint32_t rest_end=0;
        if (p->token!=end && !(shadows && p->token==';')) do {
            uint32_t first=0, kind=phase, local,default_pc=0;
            if (count==RB_PARAMETER_LIMIT) { p->status=RB_LIMIT; break; }
            if (phase==RB_PARAM_BLOCK) { error(p,"block parameter must be last"); break; }
            if (take(p,T_FORWARD)) {
                static const char *const names[]={"*","**","&"};
                static const unsigned kinds[]={RB_PARAM_REST,RB_PARAM_KEYREST,RB_PARAM_BLOCK};
                if (!(flags & C_METHOD) || phase>RB_PARAM_OPTIONAL || rest || count>RB_PARAMETER_LIMIT-3) {
                    error(p,"invalid forwarding parameter"); break;
                }
                for (i=0;i<3;++i) params[count++]=(rb_parameter){
                    local_add(&c,rb_intern(p->s,names[i],strlen(names[i]))),kinds[i],0,RB_META_PARAMETER};
                c.code->flags|=C_FORWARD; mapped=1; phase=RB_PARAM_BLOCK; if (end!=';') newlines(p); break;
            }
            if (take(p,T_DSTAR)) {
                if (phase>=RB_PARAM_KEYREST) { error(p,"invalid keyword rest order"); break; }
                kind=RB_PARAM_KEYREST; mapped=1;
                if (word(p,"nil")) {
                    if (phase>=RB_PARAM_KEYREQ) error(p,"no-keyword parameter cannot follow keywords");
                    next(p); kind=RB_PARAM_NOKEY; local=RB_NO_INDEX;
                } else if (parameter_name(p)) local=declare_local(&c,&first);
                else local=local_add(&c,rb_intern(p->s,"**",2));
                phase=kind;
            } else if (p->token==T_LABEL) {
                uint32_t jump,value;
                if (phase>RB_PARAM_KEYREQ) { error(p,"invalid keyword parameter order"); break; }
                --p->length; p->token=T_ID;
                if (!parameter_name(p)) { error(p,"local keyword name expected"); break; }
                local=declare_local(&c,&first); if (end!=';') newlines(p); mapped=1; phase=RB_PARAM_KEYREQ;
                kind=RB_PARAM_KEYREQ;
                if (p->token!=',' && p->token!=end && !(shadows && p->token==';') && !(arrow && (p->token=='{' || word(p,"do")))) {
                    kind=RB_PARAM_KEY; jump=emit(&c,OP_KEY_DEFAULT,local,0,0);
                    value=expression(&c,0); emit(&c,OP_SET,value,0,local);
                    if (p->status==RB_OK) c.code->words[jump+2]=c.code->word_count;
                }
            } else {
            if (take(p,'*')) {
                if (rest || phase==RB_PARAM_POST) { error(p,"invalid rest parameter order"); break; }
                if (phase>=RB_PARAM_KEYREQ) { error(p,"positional parameter after keywords"); break; }
                if (!mapped && parameter_name(p)) rest_end=count+1;
                kind=RB_PARAM_REST; rest=1; mapped=1;
            } else if (take(p,'&')) { kind=RB_PARAM_BLOCK; mapped=1; }
            else if (phase>=RB_PARAM_KEYREQ) { error(p,"positional parameter after keywords"); break; }
            if (p->token=='(' && kind!=RB_PARAM_REST && kind!=RB_PARAM_BLOCK) {
                uint32_t root=used;
                if (used==RB_PARAMETER_LIMIT) {p->status=RB_LIMIT;break;}
                ++used; mapped=1; local=append_value(&c,&c.code->local_names,&c.code->local_count,RB_NIL);
                nodes[root].slot=local; pattern_group(&c,nodes,&used,root,0);
                if (p->token=='=') error(p,"pattern cannot have a default");
            } else if (!parameter_name(p)) {
                if (kind!=RB_PARAM_REST && kind!=RB_PARAM_BLOCK) { error(p, "local parameter name expected"); break; }
                local=local_add(&c,rb_intern(p->s,kind==RB_PARAM_REST ? "*" : "&",1));
            } else local=declare_local(&c,&first);
            if (p->status != RB_OK) break;
            if (take(p,'=')) {
                uint32_t jump, value;
                if (kind==RB_PARAM_REST || kind==RB_PARAM_BLOCK || phase==RB_PARAM_POST)
                    error(p,"invalid optional parameter order");
                kind=phase=RB_PARAM_OPTIONAL; mapped=1;
                default_pc=jump=c.code->word_count; emit(&c,OP_DEFAULT,local,0,optional++);
                value=expression(&c,0); emit(&c,OP_SET,value,0,first);
                if (p->status==RB_OK) c.code->words[jump+2]=c.code->word_count;
            } else if (kind==RB_PARAM_OPTIONAL) kind=phase=RB_PARAM_POST;
            }
            params[count++]=(rb_parameter){local,kind,default_pc,RB_META_PARAMETER};
            if (kind==RB_PARAM_REST) phase=RB_PARAM_POST;
            if (kind==RB_PARAM_BLOCK) phase=RB_PARAM_BLOCK;
            if (end!=';') newlines(p);
            if (!take(p,',')) break;
            newlines(p);
            if (end=='|' && !mapped && (p->token=='|' || p->token==';')) {
                trailing=1; break;
            }
        } while (p->status==RB_OK);
        if (!used && end=='|' && (trailing || (count>1 && (!mapped || (rest_end && phase==RB_PARAM_POST))))) {
            c.code->flags|=C_DECOMPOSE; emit(&c,OP_DECOMPOSE,temp(&c),mapped,mapped ? count-rest_end : 0);
        } else if (!used && end=='|' && phase==RB_PARAM_OPTIONAL && count>1)
            c.code->flags|=C_DECOMPOSE; /* The first OP_DEFAULT also performs checked conversion. */
        else if (end=='|' && p->status==RB_OK) {
            uint32_t positional=0,required=0;
            for (i=0;i<count;++i) if (params[i].kind<=RB_PARAM_POST && params[i].kind!=RB_PARAM_REST) {
                ++positional; required+=params[i].kind!=RB_PARAM_OPTIONAL;
            }
            if (positional>1 || (rest && required)) prefix_word(&c,0,0,OP_AUTOSPLIT,temporaries(&c,2));
        }
        if (shadows && take(p,';')) {
            c.shadow_start=c.code->local_count;
            do {
                newlines(p);
                if (!parameter_name(p)) { error(p,"block local expected"); break; }
                (void)declare_local(&c,NULL); newlines(p);
            } while (p->status==RB_OK && take(p,','));
            if (p->status==RB_OK && mapped && c.code->word_count)
                for (i=c.shadow_start;i<c.code->local_count;++i)
                    if (rb_local_index(c.code,c.code->local_names[i],0)<c.shadow_start) {
                        p->status=header_shadows(&c,c.code,0); break;
                    }
        }
        if (end) expect(p,end);
        c.bar_header=0;
    }
    c.code->flags|=count;
    if (mapped) {
        /* Reflection groups required keywords first; defaults retain source order. */
        for (i=1;i<count;++i) {
            rb_parameter record=params[i]; uint32_t j=i;
            while (j && params[j-1].kind>record.kind) { params[j]=params[j-1]; --j; }
            params[j]=record;
        }
        c.code->flags|=C_ARGMAP; c.code->argmap_offset=c.code->metadata_bytes;
        for (i=0;i<count;++i) {
            if (!(c.code->flags & C_DECOMPOSE)) params[i].default_pc=0;
            (void)metadata(&c,&params[i]);
        }
    }
    if (arrow) {
        newlines(p);
        if (take(p,'{')) brace=1;
        else if (!parent->condition && word(p,"do")) { next(p); brace=0; }
        else error(p,"lambda body expected");
    }
    if (used && p->status==RB_OK) {
        uint32_t marker=emit(&c,OP_PATTERN,0,0,0);
        for (i=0;i<used;i=nodes[i].end) { uint32_t value=temp(&c); emit(&c,OP_GET,value,0,nodes[i].slot); pattern_emit(&c,nodes,i,value); }
        jump_target(&c,marker,c.code->word_count);
    }
    return child_body(&c,brace,redo_barrier ? NULL : parent);
}
static uint32_t invocation(compiler *c, uint32_t receiver, uint32_t selector, uint32_t *args,
                           uint32_t argc, uint32_t flags) {
    rb_site site;
    uint32_t i, offset, base, result;
    if (flags & RB_SUPER_FORWARD) {
        uint32_t packed[3], scratch=temporaries(c,4), keys=temporaries(c,6);
        emit(c,OP_ARRAY,scratch,0,0); emit(c,OP_CONST,scratch+1,constant(c,rb_fixnum(0)),0);
        emit(c,OP_KEY_INIT,keys,6,0);
        emit(c,OP_FORWARD,scratch,0,0); emit(c,OP_KEY_FORWARD,keys,0,0); packed[0]=scratch; packed[1]=keys;
        if (flags & 2u) packed[2]=args[argc-1];
        return invocation(c,receiver,selector,packed,2+((flags & 2u)!=0),
            (flags & ~RB_SUPER_FORWARD)|RB_ARGS_PACKED|RB_ARGS_KEYWORDS);
    }
    /* Evaluated temporaries already in argument order form a stable window.
     * defined? uses the MOVEs to discover dependencies. Packed and keyword
     * packets keep their own scratch space. */
    bool direct=argc && !c->query && (!(flags & ~(3u|RB_CALL_LITERAL)) || flags==RB_META_YIELD ||
        (argc==1 && (flags&~1u)==RB_ARGS_PACKED)) &&
        (args[0]&TEMP);
    for (i=1;direct && i<argc;++i) direct=args[i]==args[0]+i;
    base=direct ? args[0] : temporaries(c,argc); result=temp(c);
    if (!direct) for (i = 0; i < argc; ++i) emit(c, OP_MOVE, base + i, args[i], 0);
    site.selector = selector; site.args = base; site.argc = argc; site.flags = flags;
    offset = metadata(c, &site);
    if (flags & RB_META_YIELD) emit(c, OP_YIELD, result, offset, 0);
    else if (flags & RB_META_SUPER) emit(c, OP_SUPER, result, offset, 0);
    else emit(c, OP_SEND, result, receiver, offset);
    return result;
}
static uint32_t argument_list(compiler *c, int end, uint32_t *args) {
    parser *p = c->p;
    uint32_t count = 0;
    newlines(p);
    while (p->status == RB_OK && p->token != end) {
        if (count == 128) { error(p, "argument limit exceeded"); break; }
        args[count++] = expression(c, 0);
        newlines(p);
        if (!take(p, ',')) break;
        newlines(p);
    }
    expect(p, end); return count;
}
static uint32_t hidden_argument(compiler *c, const char *name_text) {
    rb_value symbol=rb_intern(c->p->s,name_text,strlen(name_text)); uint32_t depth=0,index,value=temp(c); compiler *at;
    for (at=c;at;at=at->outer,++depth) for (index=0;index<at->code->local_count;++index)
        if (at->code->local_names[index]==symbol) { emit(c,OP_GET,value,depth,index); return value; }
    error(c->p,"no anonymous parameter to forward");
    return value;
}
static int ellipsis_allowed(compiler *c) {
    for (;c;c=c->outer) {
        if (c->code->flags & C_FORWARD) return 1;
    }
    return 0;
}
static void pack_arguments(compiler *c, uint32_t *args, uint32_t *count, uint32_t *vector, uint32_t *flags) {
    uint32_t base,i;
    if (*flags & RB_ARGS_PACKED) return;
    base=temporaries(c,*count); *vector=temp(c);
    for (i=0;i<*count;++i) emit(c,OP_MOVE,base+i,args[i],0);
    emit(c,OP_ARRAY,*vector,base,*count); *count=1; args[0]=*vector; *flags|=RB_ARGS_PACKED;
}
static uint32_t convert_into(compiler *c, uint32_t result, uint32_t value, unsigned kind) {
    emit(c,OP_ARG_CONVERT,result,value,kind); emit(c,OP_ARG_CHECK,result,value,kind); return result;
}
static uint32_t converted_argument(compiler *c, uint32_t value, unsigned kind) {
    return convert_into(c,temp(c),value,kind);
}
static void mutable_keywords(compiler *c, uint32_t *keywords, uint32_t *init) {
    if (!*keywords) { *keywords=temp(c); emit(c,OP_HASH,*keywords,0,0); }
    else if (*init!=RB_NO_INDEX && c->p->status==RB_OK) {
        c->code->words[*init]=OP_HASH; c->code->words[*init+2]=0;
    }
    *init=RB_NO_INDEX;
}
static void merge_keywords(compiler *c, uint32_t *keywords, uint32_t *init, uint32_t value) {
    if (!*keywords) { *keywords=temp(c); *init=emit(c,OP_KEY_INIT,*keywords,1,0); }
    else mutable_keywords(c,keywords,init);
    emit(c,OP_KEY_MERGE,*keywords,value,0);
}
/* Each pending pair already owns its two send slots. Link their MOVE operands
 * by word index until the whole run has evaluated; nested expressions may
 * relocate the code buffer. Insertion callbacks then run in source order. */
enum { HASH_BATCH=128 };
static void query_record(compiler *,uint32_t,uint32_t,const char *,int);
static query_entry *query_at(query *,uint32_t);
static void query_add(compiler *c,query_list *list,uint32_t value) {
    query *q=c->query; if (!q) return;
    void *links=q->links; if (!grow(c,&links,q->used,sizeof(query_link))) return;
    q->links=links; q->links[q->used]=(query_link){value,0}; ++q->used;
    if (list->last) q->links[list->last-1].next=q->used; else list->first=q->used;
    list->last=q->used;
}
static void query_detail(compiler *c,uint32_t r,uint32_t pc,uint32_t kind,query_list list) {
    if (!c->query || c->p->status!=RB_OK) return;
    query_record(c,r,pc,NULL,0); query_entry *e=query_at(c->query,r);
    if (e) {e->check_pc=pc; e->kind=kind; e->deps=list.first;}
}
typedef struct { uint32_t first,last,count; query_list deps; } pair_run;
static void queue_pair(compiler *c, pair_run *run, uint32_t key, uint32_t value) {
    uint32_t base=temporaries(c,2),link=emit(c,OP_MOVE,base,key,0)+1;
    emit(c,OP_MOVE,base+1,value,0);
    if (c->p->status!=RB_OK) return;
    query_add(c,&run->deps,key); query_add(c,&run->deps,value);
    if (run->last) c->code->words[run->last+2]=link; else run->first=link;
    run->last=link; ++run->count;
}
static void keyword_pairs(compiler *c, uint32_t *keywords, uint32_t *init, pair_run *run, int late_splat) {
    uint32_t i=run->first,selector,n=0,skip=RB_NO_INDEX,entry;
    if (!i) return;
    /* A trailing ** changes even the first wide call-keyword run to Hash
     * batches. Its checkpoints are just after their two MOVEs. Route each
     * full batch through its stores and back to the next operand; fallthrough
     * after evaluation executes only the final batch. Plain calls defer all. */
    if (late_splat && run->count>HASH_BATCH) skip=emit(c,OP_JUMP,0,0,0);
    entry=c->code->word_count;
    mutable_keywords(c,keywords,init);
    selector=constant(c,c->p->status==RB_OK ? rb_intern(c->p->s,"[]=",3) : RB_UNDEF);
    while (i && c->p->status==RB_OK) {
        rb_site site={selector,c->code->words[i],2,RB_CALL_HASH_STORE};
        uint32_t next=c->code->words[i+2]; c->code->words[i+2]=0;
        emit(c,OP_SEND,temp(c),*keywords,metadata(c,&site));
        if (skip!=RB_NO_INDEX && ++n%HASH_BATCH==0 && next) {
            uint32_t gate=i+7; jump_target(c,gate,entry); emit(c,OP_JUMP,0,gate+4,0); entry=c->code->word_count;
        }
        i=next;
    }
    if (skip!=RB_NO_INDEX) jump_target(c,skip,entry);
    run->first=run->last=run->count=0;
}
#include "rb_literals.inc"
static int hash_label(parser *p) { return p->token==T_LABEL || p->token==T_QUOTED_LABEL; }
static void label_pair(compiler *c, int close, pair_run *run) {
    parser *p=c->p; int quoted=p->token==T_QUOTED_LABEL,uppercase=upper(p->source[p->start]);
    char last=p->source[p->start+p->length-2]; uint32_t depth,index,value;
    rb_value symbol=quoted ? RB_NIL : rb_intern(p->s,p->source+p->start,p->length-1);
    uint32_t key=quoted ? quoted_text(c,1) : literal(c,symbol); next(p); newlines(p);
    if (p->token!=',' && p->token!=close && (close || (!statement_end(p) && p->token!=')'))) value=expression(c,0);
    else {
        value=temp(c);
        if (quoted || last=='?' || last=='!') error(p,"label needs a value");
        else if (uppercase) emit(c,OP_CONSTANT,value,constant(c,symbol),0);
        else if (local_find(c,symbol,&depth,&index)) emit(c,OP_GET,value,depth,index);
        else { emit(c,OP_SELF,value,0,0); value=invocation(c,value,constant(c,symbol),NULL,0,1); }
    }
    queue_pair(c,run,key,value);
}
/* A control tail and a braced literal both build an ordinary new Hash, even
 * for a single **source. Only call keywords may use the cached storage copy. */
static uint32_t hash_body(compiler *c, int close, uint32_t first_key) {
    parser *p=c->p; pair_run run={0}; uint32_t hash=0,init=RB_NO_INDEX;
    while (p->status==RB_OK && p->token!=close) {
        if (take(p,T_DSTAR)) {
            uint32_t value;
            keyword_pairs(c,&hash,&init,&run,0); mutable_keywords(c,&hash,&init); newlines(p);
            value=expression(c,0); query_add(c,&run.deps,value); value=converted_argument(c,value,2); emit(c,OP_KEY_MERGE,hash,value,0);
        } else if (hash_label(p)) label_pair(c,close,&run);
        else {
            uint32_t key=first_key==RB_NO_INDEX ? expression(c,0) : first_key;
            if (p->status==RB_OK) freeze_text(c,c->code->word_count,key);
            first_key=RB_NO_INDEX; expect(p,T_ARROW); newlines(p); queue_pair(c,&run,key,expression(c,0));
        }
        if (run.count==HASH_BATCH) keyword_pairs(c,&hash,&init,&run,0);
        if (close) newlines(p);
        if (!take(p,',')) break;
        newlines(p);
    }
    if (close) expect(p,close);
    keyword_pairs(c,&hash,&init,&run,0); mutable_keywords(c,&hash,&init);
    query_detail(c,hash,c->code->word_count-4,Q_HASH,run.deps); return hash;
}
/* Whitespace distinguishes f -1 from f - 1 and f [1] from f[1]. A name
 * already classified as a local never comes here for an implicit send. */
static int command_operand(parser *p) {
    if (!p->start || !strchr(" \t\r",p->source[p->start-1])) return 0;
    switch (p->token) {
    case T_ID: return !keyword(p) || word(p,"nil") || word(p,"false") || word(p,"true") || word(p,"self") || word(p,"defined?");
    case T_STRING: case T_INT: case T_FLOAT: case T_SYMBOL: case T_QUOTED_SYMBOL: case T_EXCEPTION: case T_LAMBDA:
    case T_LABEL: case T_QUOTED_LABEL: case T_GLOBAL: case T_IVAR: case '[': return 1;
    case T_SHL: return p->position<p->size && (alpha(p->source[p->position]) || strchr("_'\"-~",p->source[p->position]));
    case '+': case '-': case '*': case '&': case T_DSTAR:
        return p->position<p->size && !strchr(" \t\r\n;",p->source[p->position]);
    default: return 0;
    }
}
/* An operator assignment keeps its receiver/index window across arbitrary
 * Ruby calls. Lazy operators branch over both the RHS and the write. */
static uint32_t update_rhs(compiler *c,uint32_t old,uint32_t *skip) {
    parser *p=c->p; const char *op=p->source+p->start; size_t n=p->length-1;
    if (n==2 && (op[0]=='|' || op[0]=='&')) {
        *skip=emit(c,op[0]=='|' ? OP_BRANCH_TRUE : OP_BRANCH_FALSE,old,0,0);
        next(p); newlines(p); emit(c,OP_MOVE,old,expression(c,0),0); return old;
    } else {
        uint32_t selector=constant(c,rb_intern(p->s,op,n)),rhs;
        *skip=RB_NO_INDEX; next(p); newlines(p); rhs=expression(c,0);
        return invocation(c,old,selector,&rhs,1,0);
    }
}
static uint32_t arguments(compiler *c, uint32_t recv, uint32_t selector, uint32_t flags, int end, int assignable) {
    uint32_t args[128], count=0, vector=0, keywords=0, block_arg=RB_NO_INDEX;
    pair_run pairs={0}; uint32_t key_init=RB_NO_INDEX;
    parser *p = c->p;
    int command=!end && p->token!='(' && command_operand(p);
    unsigned query_kind=Q_CALL|((flags & 1u) && !end ? Q_IMPLICIT : 0u);
    if (end || take(p, '(') || command) {
        int close=end ? end : command ? 0 : ')', condition=c->condition;
        int outer_command=c->command; c->command=command; c->condition=command; if (!command) newlines(p);
        while (p->status==RB_OK && p->token!=close) {
            uint32_t value; int key=take(p,T_DSTAR),splat=!key && take(p,'*'),block=!key && !splat && take(p,'&');
            if (count==128) { error(p,"argument limit exceeded"); break; }
            if (block && (flags & RB_META_YIELD)) error(p,"yield does not accept a block argument");
            if (key || block) keyword_pairs(c,&keywords,&key_init,&pairs,key);
            if (p->token==T_FORWARD && (peek_token(p)==close || peek_token(p)==',')) { next(p);
                if (key || splat || block || keywords || pairs.first || !ellipsis_allowed(c) || (flags & RB_META_YIELD)) error(p,"invalid argument forwarding");
                pack_arguments(c,args,&count,&vector,&flags);
                value=converted_argument(c,hidden_argument(c,"*"),0); emit(c,OP_ARG_APPEND,vector,value,1);
                value=converted_argument(c,hidden_argument(c,"**"),2); merge_keywords(c,&keywords,&key_init,value);
                block_arg=converted_argument(c,hidden_argument(c,"&"),1); flags|=2u; newlines(p); break;
            }
            /* A sole positional splat can lend its converted Array to SEND.
             * Further operands (including a setter RHS) can run Ruby and
             * mutate it, so those still take a snapshot before evaluation. */
            int borrow=splat && !end && !count && !keywords && !pairs.first &&
                !(flags&~1u) && !c->query;
            if (splat && !borrow) pack_arguments(c,args,&count,&vector,&flags);
            /* Reserve the final argument before compiling &expr. Retain the
             * original operand separately across a suspending to_proc. */
            if (block) block_arg=temp(c);
            if (!key && !splat && !block && hash_label(p)) {
                label_pair(c,close,&pairs);
                goto next_argument;
            }
            if ((key || splat || block) && (p->token==close || p->token==','))
                value=hidden_argument(c,key ? "**" : splat ? "*" : "&");
            else value=expression(c,0);
            if (!block && (key || splat || p->token!=T_ARROW)) query_add(c,&pairs.deps,value);
            if (block) { convert_into(c,block_arg,value,1); flags|=2u; if (!command) newlines(p); break; }
            if (key || splat) value=converted_argument(c,value,key ? 2u : 0u);
            if (borrow && (p->token==close || (command && p->token!=',' && p->token!=T_ARROW))) {
                args[count++]=value;
                flags|=RB_ARGS_PACKED;
                goto next_argument;
            }
            if (borrow) pack_arguments(c,args,&count,&vector,&flags);
            if (key) merge_keywords(c,&keywords,&key_init,value);
            else if (take(p,T_ARROW)) {
                if (p->status==RB_OK) freeze_text(c,c->code->word_count,value);
                newlines(p); queue_pair(c,&pairs,value,expression(c,0));
            } else {
                if (keywords || pairs.first) error(p,"positional argument after keywords");
                if (flags & RB_ARGS_PACKED) emit(c,OP_ARG_APPEND,vector,value,(uint32_t)splat);
                else args[count++]=value;
            }
next_argument:
            if (pairs.count && pairs.count%HASH_BATCH==0) {
                if (keywords) keyword_pairs(c,&keywords,&key_init,&pairs,0);
                else emit(c,OP_JUMP,0,c->code->word_count+4,0);
            }
            if (!command) newlines(p);
            if (!take(p,',')) break;
            newlines(p);
        }
        if (!command) expect(p,close);
        c->condition=condition; c->command=outer_command;
    }
    keyword_pairs(c,&keywords,&key_init,&pairs,0);
    if (end == ']' && (p->token=='=' || p->token==T_OP_ASSIGN)) {
        uint32_t rhs,skip=RB_NO_INDEX; int compound=p->token==T_OP_ASSIGN;
        if (!assignable) error(p, "invalid index assignment position");
        if (keywords) error(p,"keywords are not allowed in index assignment");
        if (p->token==T_OP_ASSIGN) rhs=update_rhs(c,invocation(c,recv,selector,args,count,flags),&skip);
        else {
            if (p->status==RB_OK && !flags && count==1 && !c->query && !(p->s->flags&RB_PORTABLE_CODE) &&
                freeze_text(c,c->code->word_count,args[0])) flags=RB_ARGS_TEXT;
            next(p); newlines(p); rhs = expression(c, 0);
        }
        if (count == 128) error(p, "argument limit exceeded");
        else if (flags & RB_ARGS_PACKED) {
            emit(c,OP_ARG_APPEND,vector,rhs,0);
            selector=constant(c,p->status==RB_OK ? rb_intern(p->s,"[]=",3) : RB_UNDEF);
            (void)invocation(c,recv,selector,args,count,flags);
        } else {
            args[count++] = rhs;
            selector = constant(c, p->status == RB_OK ? rb_intern(p->s, "[]=", 3) : RB_UNDEF);
            (void)invocation(c, recv, selector, args, count, flags);
        }
        if (skip!=RB_NO_INDEX) jump_target(c,skip,c->code->word_count);
        if (c->query && p->status==RB_OK) {
            uint32_t pc=c->code->word_count-4,out=temp(c); query_add(c,&pairs.deps,rhs); emit(c,OP_MOVE,out,rhs,0);
            query_detail(c,out,pc,compound ? Q_COMPOUND : Q_CALL,pairs.deps); return out;
        }
        return rhs; /* Assignment keeps its RHS even if []= returns something else. */
    }
    if (flags & RB_META_YIELD) {
        if (block_here(c)) error(p, "yield does not accept a literal block");
    } else if (block_here(c)) {
        int brace=p->token=='{'; next(p);
        if (flags & 2u) error(p,"both block argument and literal block supplied");
        rb_code *child = nested(c, C_PROC | C_BLOCK, brace,0);
        uint32_t block = temp(c);
        if (count == 128) error(p, "argument limit exceeded");
        else {
            if (child) emit(c, OP_PROC, block, constant(c, rb_heap_value(child)), 0);
            block_arg=block; flags |= 2u | RB_CALL_LITERAL;
        }
    }
    if (keywords) { if (count==128) error(p,"argument limit exceeded"); else args[count++]=keywords; flags|=RB_ARGS_KEYWORDS; }
    if (flags & 2u) { if (count==128) error(p,"argument limit exceeded"); else args[count++]=block_arg; }
    uint32_t result=invocation(c,recv,selector,args,count,flags);
    query_detail(c,result,c->code->word_count-4,query_kind,pairs.deps); return result;
}
static uint32_t number_literal(compiler *c, int negative) {
    parser *p=c->p; rb_value v; uint32_t result;
    if (p->token==T_INT) v=rb_integer_literal(p->s,p->integer,negative);
    else {
        uint64_t bits=0;
        if (!rb_decimal_bits(p->source+p->start,p->length,&bits)) error(p,"invalid Float literal");
        v=rb_float_new(p->s,bits ^ (negative ? RB_SIGN : 0));
    }
    result=literal(c,v); next(p); return result;
}
static uint32_t loop_test(compiler *c) {
    parser *p=c->p; uint32_t value; int condition=c->condition;
    next(p); newlines(p); c->condition=1; value=expression(c,0); c->condition=condition;
    if (word(p,"do")) next(p); else if (!take(p,';')) error(p,"loop condition requires do or a separator");
    return value;
}
/* Consume the header in the surrounding scope; only the body is passed to each.
 * Word 0 assigns the anonymous argument. Redo resumes just after that store. */
static uint32_t scalar_for(compiler *c) {
    compiler body; parser *p=c->p; uint32_t depth,index,recv,block;
    next(p); newlines(p);
    if (!local_name(p) || (p->length==2 && p->source[p->start]=='_' &&
        p->source[p->start+1]>='1' && p->source[p->start+1]<='9')) { error(p,"local for target expected"); return 0; }
    if (!child_scope(&body,c,C_PROC|C_BLOCK|C_FOR|1u)) return 0;
    local_add(&body,RB_NIL); local_target(&body,name(p),&depth,&index);
    emit(&body,OP_SET,0,depth,index); next(p);
    if (!word(p,"in")) { error(p,"in expected"); return 0; }
    recv=loop_test(c);
    child_body(&body,0,c); block=temp(c); emit(c,OP_PROC,block,constant(c,rb_heap_value(body.code)),0);
    c->void_value=0;
    return invocation(c,recv,constant(c,p->status==RB_OK ? rb_intern(p->s,"each",4) : RB_UNDEF),&block,1,2u|RB_CALL_LITERAL);
}
static uint32_t defined_expression(compiler *c);
/* A queried receiver may need its ordinary value. Reserve a return jump after
 * that exact expression; argument checks can then invoke just this interval. */
static void query_record(compiler *c,uint32_t r,uint32_t first,const char *desc,int receiver) {
    query *q=c->query; uint32_t slot,cap; query_entry *ent;
    if (!q || c->p->status!=RB_OK || !(r&TEMP) || (r&~TEMP)<q->base) return;
    slot=(r&~TEMP)-q->base;
    if (slot>=q->capacity) {
        cap=(uint32_t)rb_code_capacity((size_t)slot+1); ent=rb_mem(c->p->s,q->entries,(size_t)q->capacity*sizeof(*ent),(size_t)cap*sizeof(*ent));
        if (!ent) {c->p->status=RB_OOM;return;}
        memset(ent+q->capacity,0,(cap-q->capacity)*sizeof(*ent)); q->entries=ent; q->capacity=cap;
    }
    ent=q->entries+slot;
    if (ent->op_pc && first<ent->first) ent->first=first;
    if (desc || !ent->op_pc || (ent->pad ? ent->pad+4 : ent->op_pc+4)!=c->code->word_count) {
        ent->first=first; ent->op_pc=c->code->word_count-4; ent->pad=0; ent->description=desc;
    }
    if (receiver && !ent->pad) {
        ent->guard=temp(c);ent->pad=emit(c,OP_BRANCH_TRUE,ent->guard,c->code->word_count+4,0);
    }
}
static uint32_t range_literal(compiler *c,uint32_t left) {
    parser *p=c->p; unsigned exclusive=p->token==T_FORWARD; uint32_t base=temporaries(c,2),right,r=temp(c);
    next(p);
    right=statement_end(p) || p->token==')' || p->token==']' || p->token==',' || word(p,"then") ? literal(c,RB_NIL) : expression(c,P_RANGE);
    emit(c,OP_MOVE,base,left,0); emit(c,OP_MOVE,base+1,right,0); emit(c,OP_RANGE_COMPARE,r,base,0); emit(c,OP_RANGE,r,base,exclusive);
    if (p->token==T_RANGE || p->token==T_FORWARD) error(p,"range operators cannot be chained");
    return r;
}
static uint32_t control_array(compiler *,uint32_t,uint32_t);

static uint32_t array_literal(compiler *c) {
    parser *p=c->p;
    uint32_t tail=0,n=0,vec=RB_NO_INDEX;
    newlines(p);
    while (p->status==RB_OK && p->token!=']') {
        int splat=take(p,'*');
        uint32_t v=expression(c,0);
        if (splat) {
            v=converted_argument(c,v,0);
            if (vec==RB_NO_INDEX) vec=control_array(c,tail,n);
        }
        if (vec!=RB_NO_INDEX) emit(c,OP_ARG_APPEND,vec,v,(unsigned)splat);
        else { tail=emit(c,OP_MOVE,tail,v,0); ++n; }
        newlines(p);
        if (!take(p,',')) break;
        newlines(p);
    }
    expect(p,']');
    return vec==RB_NO_INDEX ? control_array(c,tail,n) : vec;
}

static uint32_t word_array(compiler *c) {
    parser *p=c->p; const char *s=p->source;
    size_t i=p->position+1; uint32_t tail=0,n=0;
    int symbol=s[i-1]=='i';
    char open=s[i++],close=open=='(' ? ')' : open=='[' ? ']' : open=='{' ? '}' : open=='<' ? '>' : open;
    while (i<p->size && p->status==RB_OK) {
        if (s[i]==close) { p->position=i+1; next(p); return control_array(c,tail,n); }
        if (strchr(" \t\r\n",s[i])) { ++i; continue; }
        size_t from=i;
        while (i<p->size && s[i]!=close && !strchr(" \t\r\n",s[i])) ++i;
        rb_value v=symbol ? rb_intern(p->s,s+from,i-from) : text_piece(p,from,i,'\'',0,0);
        uint32_t r=literal(c,v);
        tail=emit(c,OP_MOVE,tail,r,0); ++n;
    }
    error(p,"unterminated word array"); return 0;
}

static uint32_t primary(compiler *c, int assignable) {
    parser *p = c->p;
    uint32_t r = 0,first=c->code->word_count; const char *description=NULL;
    if (p->status != RB_OK) return 0;
    c->void_value=0;
    if (++p->depth > 64) { error(p, "parser nesting limit exceeded"); --p->depth; return 0; }
    if (word(p,"break") || word(p,"next") || word(p,"redo") || word(p,"retry") || word(p,"return"))
        error(p,"unexpected void value expression");
    else if (word(p,"__FILE__")) {
        r=literal(c,p->filename!=RB_NIL ? p->filename : rb_string_new(p->s,"(eval)",6)); next(p);
    } else if (p->token=='/') {
        size_t from=p->position,i=from;
        while (i<p->size && p->source[i]!='/') {
            if (p->source[i]=='\\' && i+1<p->size) ++i;
            ++i;
        }
        if (i==p->size) error(p,"unterminated regexp");
        else {
            uint32_t klass=temp(c);
            emit(c,OP_CONSTANT,klass,constant(c,rb_intern(p->s,"Regexp",6)),0);
            uint32_t arg=literal(c,rb_string_new(p->s,p->source+from,i-from));
            r=invocation(c,klass,constant(c,rb_intern(p->s,"new",3)),&arg,1,0);
            p->position=i+1;
            while (p->position<p->size && strchr("xim",p->source[p->position])) ++p->position;
            next(p);
        }
    }
    else if (word(p,"defined?")) {r=defined_expression(c); description="expression";}
    else if (word(p, "if") || word(p, "unless")) {r = conditional(c); description="expression";}
    else if (word(p,"case")) r=case_expression(c);
    else if (p->token==T_RANGE || p->token==T_FORWARD) r=range_literal(c,literal(c,RB_NIL));
    else if (loop_word(p)) r=prefix_loop(c);
    else if (word(p,"for")) r=scalar_for(c);
    else if (word(p,"class") || word(p,"module")) r=definition(c);
    else if (p->token==T_GLOBAL) {
        r=temp(c); emit(c,OP_NAMED,r,constant(c,name(p)),RB_GLOBAL_READ); next(p);
    }
    else if (take(p, T_EXCEPTION)) { r = temp(c); emit(c, OP_EXCEPTION, r, 0, 0); }
    else if (word(p, "begin")) r = protected_body(c);
    else if (p->token==T_INT || p->token==T_FLOAT) r=number_literal(c,0);
    else if (p->token==T_IVAR) {
        uint32_t key=constant(c,name(p));
        r=temp(c); emit(c,OP_IVAR_GET,r,key,0); next(p);
    }
    else if (p->token == T_SYMBOL) {
        r = literal(c, rb_intern(p->s, p->source + p->start + 1, p->length - 1)); next(p);
    } else if (p->token == T_STRING || p->token==T_QUOTED_SYMBOL) {
        r=quoted_text(c,p->token==T_QUOTED_SYMBOL); next(p);
    } else if (p->token==T_SHL) { r=heredoc(c); next(p);
    } else if (take(p, '(')) {
        int condition=c->condition,bar=c->bar_header,command=c->command; c->condition=c->bar_header=c->command=0;
        newlines(p); r = p->token == ')' ? literal(c, RB_NIL) : statement(c);
        while (p->status==RB_OK && take(p,';')) if (p->token!=';' && p->token!=')') {
            rb_gc_poll(p->s); r=statement(c);
        }
        expect(p, ')'); c->condition=condition; c->bar_header=bar; c->command=command;
    }
    else if (take(p, '{')) {
        int condition=c->condition; c->condition=0;
        newlines(p); r=hash_body(c,'}',RB_NO_INDEX);
        c->condition=condition; c->void_value=0;
    } else if (take(p, '[')) {
        int condition=c->condition; c->condition=0;
        r=array_literal(c); c->condition=condition;
    } else if (p->token=='%' && p->position+1<p->size &&
               (p->source[p->position]=='w' || p->source[p->position]=='i')) {
        r=word_array(c);
    } else if (p->token=='!' || p->token=='~') {
        uint32_t sel=constant(c,name(p)); next(p); newlines(p);
        uint32_t recv=primary(c,0);
        r=invocation(c,recv,sel,NULL,0,0);
    } else if (take(p,T_LAMBDA)) {
        rb_code *child=nested(c,C_PROC,2,0);
        r=temp(c); if (child) emit(c,OP_PROC,r,constant(c,rb_heap_value(child)),RB_PROC_LAMBDA);
    } else if (word(p, "super")) {
        uint32_t flags=RB_META_SUPER;
        next(p); if (p->token!='(' && !command_operand(p)) flags|=RB_SUPER_FORWARD;
        r=arguments(c,0,0,flags,0,0);
    } else if (word(p, "yield")) {
        if (!c->query && !control_context(c, C_METHOD)) error(p, "yield outside a method");
        next(p);
        r = arguments(c, 0, 0, RB_META_YIELD, 0, 0);
    } else if (word(p, "nil") || word(p, "true") || word(p, "false")) {
        r = literal(c, word(p, "nil") ? RB_NIL : (word(p, "true") ? RB_TRUE : RB_FALSE)); next(p);
    } else if (word(p, "self")) { r = temp(c); emit(c, OP_SELF, r, 0, 0); next(p); }
    else if (p->token == T_ID && !keyword(p)) {
        rb_value symbol = name(p);
        uint32_t depth, index;
        int uppercase = upper(p->source[p->start]) && !method_suffix(p);
        next(p);
        if (take(p, '=')) {
            error(p, "invalid assignment position");
        } else if (uppercase && p->token != '(' && !block_here(c)) { r = temp(c); emit(c, OP_CONSTANT, r, constant(c,symbol), 0); }
        else if (p->token != '(' && !block_here(c) && local_find(c, symbol, &depth, &index)) {
            r=temp(c); emit(c,OP_GET,r,depth,index);
        } else {
            uint32_t receiver = temp(c); emit(c, OP_SELF, receiver, 0, 0);
            query_record(c,receiver,first,"self",1);
            r = arguments(c, receiver, constant(c,symbol), 1, 0, 0);
        }
    } else if (take(p, '-')) {
        if ((p->token==T_INT || p->token==T_FLOAT) && peek_token(p)!=T_DSTAR) r=number_literal(c,1);
        else {
            uint32_t receiver = expression(c,P_MULTIPLY);
            query_record(c,receiver,first,NULL,1);
            r = invocation(c, receiver, constant(c, rb_intern(p->s, "-@", 2)), NULL, 0, 0);
        }
    } else if (take(p, '+')) {
        if (p->token==T_INT || p->token==T_FLOAT) r=number_literal(c,0);
        else {
            uint32_t receiver=primary(c,0);
            query_record(c,receiver,first,NULL,1);
            r=invocation(c,receiver,constant(c,rb_intern(p->s,"+@",2)),NULL,0,0);
        }
    } else { error(p, "expression expected"); if (p->token != T_EOF) next(p); }
    while (p->status == RB_OK && (p->token == '.' || p->token == '[' || p->token==T_SCOPE)) {
        uint32_t selector;
        int literal_self = c->code->word_count>=4 &&
            c->code->words[c->code->word_count-4]==OP_SELF &&
            c->code->words[c->code->word_count-3]==r;
        query_record(c,r,first,description,1); description=NULL;
        if (c->void_value) { error(p,"unexpected void value expression"); break; }
        if (take(p,T_SCOPE)) {
            uint32_t result=temp(c);
            if (p->token!=T_ID || !upper(p->source[p->start]) || method_suffix(p) || keyword(p))
                error(p,"constant name expected");
            selector=constant(c,name(p)); next(p); emit(c,OP_CONSTANT_AT,result,r,selector); r=result;
        } else if (take(p, '.')) {
            if (p->token==T_ID && !method_suffix(p) && peek_token(p)==T_OP_ASSIGN) {
                uint32_t get=constant(c,name(p)),set=setter_symbol(c),old,skip,rhs;
                if (!assignable) error(p,"invalid attribute assignment position");
                next(p); old=invocation(c,r,get,NULL,0,literal_self ? 1u : 0u); rhs=update_rhs(c,old,&skip);
                (void)invocation(c,r,set,&rhs,1,literal_self ? 1u : 0u);
                if (skip!=RB_NO_INDEX) jump_target(c,skip,c->code->word_count);
                r=rhs; description="assignment";
            } else if (p->token==T_ID && !method_suffix(p) && peek_token(p)=='=') {
                uint32_t rhs;
                if (!assignable) error(p,"invalid attribute assignment position");
                selector=setter_name(c); newlines(p); rhs=expression(c,0);
                (void)invocation(c,r,selector,&rhs,1,literal_self ? 1u : 0u); r=rhs;
                if (c->query && p->status==RB_OK) {query_list deps={0};uint32_t pc=c->code->word_count-4;
                    r=temp(c);emit(c,OP_MOVE,r,rhs,0);query_add(c,&deps,rhs);query_detail(c,r,pc,Q_CALL,deps);}
            } else { selector = method_name(c); r = arguments(c, r, selector, literal_self ? 1u : 0u, 0, 0);
                if (c->query && p->status==RB_OK) {query_entry *e=query_at(c->query,r); if(e) e->kind&=~Q_IMPLICIT;}
            }
        } else {
            next(p); selector = constant(c, rb_intern(p->s, "[]", 2));
            r = arguments(c, r, selector, literal_self ? 1u : 0u, ']', assignable);
        }
    }
    query_record(c,r,first,description,0); --p->depth; return r;
}
/* A statement or a short-circuited RHS need not produce a value. In every
 * required operand position diagnose the syntactic result, not reachability. */
static uint32_t expression(compiler *c, int precedence) {
    uint32_t result=parsed_expression(c,precedence);
    if (c->void_value) error(c->p,"unexpected void value expression");
    return result;
}
/* Classify the test without removing any instruction or local declaration.
 * Literal-dead conditional arms do not install a dynamic redo catch. */
static int guard_truth(compiler *c,uint32_t r) {
    rb_code *b=c->code; uint32_t n=b->word_count;
    if (c->p->status!=RB_OK || !(r&TEMP)) return -1;
    if (r==c->truth_reg) return c->truth_value;
    if (n>=4 && b->words[n-3]==r) {
        if (b->words[n-4]==OP_CONST) return rb_truthy(b->constants[b->words[n-2]]);
        if (b->words[n-4]==OP_ARRAY) return 1;
    }
    return -1;
}
static uint32_t parsed_expression(compiler *c, int precedence) {
    uint32_t left,start=c->code->word_count,first=c->code->handler_count;
    parser *p = c->p;
    int level;
    if (p->status != RB_OK) return 0;
    if (++p->depth > 64) { error(p,"parser nesting limit exceeded"); --p->depth; return 0; }
    /* Ruby permits an assignment on the RHS of &&/|| without parentheses. */
    if (precedence <= P_AND && (p->token==T_GLOBAL || p->token==T_IVAR || (p->token==T_ID && !keyword(p)))) {
        int token = peek_token(p);
        if (p->status != RB_OK) { --p->depth; return 0; }
        if (token == '=' || token==T_OP_ASSIGN) {
            rb_value symbol = name(p);
            int ivar=p->token==T_IVAR;
            uint32_t key=0, index=0, skip=RB_NO_INDEX;
            int global=p->token==T_GLOBAL, is_const=p->token==T_ID && upper(p->source[p->start]);
            if (is_const && (control_context(c,C_METHOD) || method_suffix(p))) error(p,"invalid constant assignment");
            if (ivar || global || is_const) key=constant(c,symbol);
            else {
                if (!local_name(p)) error(p,"invalid local assignment name");
                if (p->status==RB_OK) local_target(c,symbol,&key,&index);
            }
            if (p->status != RB_OK) { --p->depth; return 0; }
            next(p);
            if (token==T_OP_ASSIGN) { left=temp(c); emit(c,global ? OP_NAMED : is_const ? OP_CONSTANT : ivar ? OP_IVAR_GET : OP_GET,left,key,index); left=update_rhs(c,left,&skip); }
            else { next(p); newlines(p); left=expression(c,0); }
            if (global || is_const) emit(c,OP_NAMED,left,key,global ? RB_GLOBAL_WRITE : RB_CONSTANT_WRITE);
            else emit(c,ivar ? OP_IVAR_SET : OP_SET,left,key,index);
             if (skip!=RB_NO_INDEX) jump_target(c,skip,c->code->word_count);
             query_record(c,left,start,"assignment",0);
            --p->depth; return left;
        }
    }
    left = primary(c, precedence <= P_AND);
    while (p->status == RB_OK && !(c->bar_header && p->token=='|') && (level = operator_precedence(p->token)) > precedence) {
        uint32_t right;
        if (c->void_value) { error(p,"unexpected void value expression"); break; }
        if (level==P_RANGE) left=range_literal(c,left);
        else if (level <= P_AND) {
            uint32_t result = temp(c), skip;
            int truth=guard_truth(c,left),short_value=level==P_OR;
            emit(c, OP_MOVE, result, left, 0);
            skip = emit(c, level == P_AND ? OP_BRANCH_FALSE : OP_BRANCH_TRUE, left, 0, 0);
            next(p); newlines(p); right = parsed_expression(c, level); c->void_value=0;
            if (truth>=0 && truth!=short_value) truth=guard_truth(c,right);
            c->truth_reg=result; c->truth_value=truth;
            emit(c, OP_MOVE, result, right, 0); jump_target(c, skip, c->code->word_count);
            left = result;
        } else {
            uint32_t selector = constant(c, name(p));
            query_record(c,left,start,NULL,1);
            next(p); newlines(p); right = expression(c, level-(level==P_POWER));
            left = invocation(c, left, selector, &right, 1, 0);
            query_record(c,left,start,NULL,0);
            if (level == P_EQUAL && operator_precedence(p->token) == P_EQUAL)
                error(p, "equality operators require parentheses to chain");
        }
    }
    if (!precedence && p->status==RB_OK && p->token=='?') {
        /* Below ranges, right associative. A trailing rescue protects the
         * whole conditional. As in if, only a reachable arm adds effects. */
        int truth=guard_truth(c,left),effects=c->effects,command=c->command;
        uint32_t result=temp(c),skip,done,arm;
        if (c->void_value) error(p,"unexpected void value expression");
        skip=emit(c,OP_BRANCH_FALSE,left,0,0);
        c->command=1; c->effects=0;
        next(p); newlines(p); arm=expression(c,0);
        emit(c,OP_MOVE,result,arm,0);
        if (truth!=0) effects|=c->effects;
        done=emit(c,OP_JUMP,0,0,0);
        jump_target(c,skip,c->code->word_count);
        /* After a complete arm, the colon in e.g. 1:-1 is a separator. */
        if (p->token==T_SYMBOL || p->token==T_QUOTED_SYMBOL) {
            p->position=p->start+1; p->token=':';
        }
        c->effects=0; expect(p,':'); newlines(p); arm=expression(c,0);
        emit(c,OP_MOVE,result,arm,0);
        if (truth!=1) effects|=c->effects;
        c->effects=effects; c->command=command;
        jump_target(c,done,c->code->word_count);
        left=result; query_record(c,left,start,"expression",0);
    }
    if (!precedence && !c->command && p->status==RB_OK && word(p,"rescue")) left=rescue_modifier(c,start,first,left);
    --p->depth; return left;
}
static uint32_t conditional(compiler *c) {
    parser *p = c->p;
    int invert = word(p, "unless"), void_value=1,live=1,effects=c->effects;
    uint32_t result = literal(c, RB_NIL), exits = RB_NO_INDEX;
    do {
        uint32_t condition, skip, body; int truth;
        c->effects=0; next(p); newlines(p); condition = expression(c, 0); truth=guard_truth(c,condition);
        if (live) effects|=c->effects;
        if (!word(p, "then")) {
            if (!take(p, ';')) error(p, "condition requires then or a separator");
            while (take(p, ';')) {}
        }
        if (word(p, "then")) next(p);
        skip = emit(c, invert ? OP_BRANCH_TRUE : OP_BRANCH_FALSE, condition, 0, 0);
        c->effects=0; body = sequence(c, 0); void_value &= c->void_value; emit(c, OP_MOVE, result, body, 0);
        if (live && truth!=invert) effects|=c->effects;
        if (truth>=0 && truth!=invert) live=0;
        /* Pending exits form a word-PC chain, so an elsif list needs no arena. */
        exits = emit(c, OP_JUMP, 0, exits, 0);
        jump_target(c, skip, c->code->word_count);
    } while (p->status == RB_OK && !invert && word(p, "elsif"));
    if (p->status != RB_OK) return result;
    if (word(p, "else")) {
        uint32_t body;
        c->effects=0; next(p); body = sequence(c, 0); void_value &= c->void_value; emit(c, OP_MOVE, result, body, 0);
        if (live) effects|=c->effects;
    } else void_value=0;
    if (word(p, "end")) next(p); else error(p, "end expected");
    while (p->status == RB_OK && exits != RB_NO_INDEX) {
        uint32_t previous = c->code->words[exits+2];
        jump_target(c, exits, c->code->word_count); exits = previous;
    }
    c->effects=effects; c->void_value=void_value; return result;
}
static void resolve_jumps(compiler *c,uint32_t chain,uint32_t pc) {
    while (c->p->status==RB_OK && chain!=RB_NO_INDEX) {
        uint32_t prev=c->code->words[chain+2]; jump_target(c,chain,pc); chain=prev;
    }
}
static uint32_t case_expression(compiler *c) {
    parser *p=c->p; uint32_t result=literal(c,RB_NIL),subject=RB_NO_INDEX,exits=RB_NO_INDEX;
    int void_value=1;
    next(p);
    if (p->token!=';' && !word(p,"when")) subject=expression(c,0);
    while (take(p,';')) {}
    if (!word(p,"when")) error(p,"when expected");
    while (p->status==RB_OK && word(p,"when")) {
        uint32_t matches=RB_NO_INDEX,skip,body;
        next(p);
        do {
            uint32_t test,head=0,end=0; newlines(p); int splat=take(p,'*'); test=expression(c,0);
            if (splat) {
                uint32_t work=temporaries(c,3),copy=temp(c); test=converted_argument(c,test,0);
                emit(c,OP_ARRAY,copy,0,0); emit(c,OP_ARG_APPEND,copy,test,1);
                emit(c,OP_CONST,work,constant(c,rb_fixnum(0)),0); head=emit(c,OP_CASE_NEXT,work,copy,0);
                end=emit(c,OP_BRANCH_FALSE,work+2,0,0); test=work+1;
            }
            if (subject!=RB_NO_INDEX) test=invocation(c,test,constant(c,rb_intern(p->s,"===",3)),&subject,1,0);
            matches=emit(c,OP_BRANCH_TRUE,test,matches,0);
            if (splat) {emit(c,OP_JUMP,0,head,0);jump_target(c,end,c->code->word_count);}
        } while (take(p,','));
        if (word(p,"then")) next(p); else if (!take(p,';')) error(p,"when requires then or separator");
        skip=emit(c,OP_JUMP,0,0,0); resolve_jumps(c,matches,c->code->word_count);
        body=sequence(c,0); void_value&=c->void_value; emit(c,OP_MOVE,result,body,0);
        exits=emit(c,OP_JUMP,0,exits,0); jump_target(c,skip,c->code->word_count);
    }
    if (word(p,"else")) { uint32_t body; next(p); body=sequence(c,0); void_value&=c->void_value; emit(c,OP_MOVE,result,body,0); }
    else void_value=0;
    if (word(p,"end")) next(p); else error(p,"end expected");
    resolve_jumps(c,exits,c->code->word_count); c->void_value=void_value; return result;
}
static uint32_t region(compiler *c, unsigned kind) {
    uint32_t id=c->code->handler_count;
    void *data=c->code->handlers;
    if (!grow(c,&data,id,sizeof(rb_handler))) return RB_NO_INDEX;
    c->code->handlers=data; ++c->code->handler_count; ++c->code->unwind_reserve;
    memset(&c->code->handlers[id],0,sizeof(rb_handler));
    c->code->handlers[id].next=c->handler; c->handler=id;
    c->code->handlers[id].kind=kind; c->code->handlers[id].value_slot=temp(c);
    return id;
}
static query_entry *query_at(query *q,uint32_t r) {
    uint32_t n=(r&~TEMP)-q->base;
    return (r&TEMP) && n<q->capacity && q->entries[n].op_pc ? &q->entries[n] : NULL;
}
static const char *query_test(compiler *c,query *q,uint32_t r,unsigned depth,int need_value) {
    query_entry *e=query_at(q,r),*recv; rb_code *b=c->code; uint32_t w[4],i,n=0,mode=RB_NO_INDEX,key=0,receiver=0,probe,entry,pc;
    const char *description="expression";
    if (!e || c->p->status!=RB_OK) return description;
    if (depth==64) {error(c->p,"defined? nesting limit");return description;}
    entry=e->first; pc=e->kind ? e->check_pc : e->op_pc;
    if (e->description || e->kind==Q_COMPOUND) {description=e->description ? e->description : "assignment";goto done;}
    memcpy(w,b->words+pc,sizeof(w));
    if (e->kind!=Q_HASH)
    switch (w[0]) {
    case OP_CONST: {rb_value v=b->constants[w[2]]; description=v==RB_NIL ? "nil" : v==RB_TRUE ? "true" : v==RB_FALSE ? "false" : description;goto done;}
    case OP_SELF: description="self";goto done;
    case OP_SET: description="assignment";goto done;
    case OP_EXCEPTION: description="global-variable";goto done;
    case OP_GET: description="local-variable";goto done;
    case OP_IVAR_GET:
        probe=temp(c); emit(c,OP_IVAR_GET,probe,w[2],1);
        q->miss=emit(c,OP_BRANCH_FALSE,probe,q->miss,0);
        description="instance-variable";goto done;
    case OP_CONSTANT: case OP_CONSTANT_AT:
        mode=w[0]==OP_CONSTANT ? RB_PROBE_CONST : RB_PROBE_AT; description="constant";
        key=w[0]==OP_CONSTANT ? w[2] : w[3]; receiver=w[0]==OP_CONSTANT ? 0 : w[2]; break;
    case OP_SEND: case OP_YIELD: case OP_SUPER: {
        rb_site site; memcpy(&site,b->metadata+(w[0]==OP_SEND ? w[3] : w[2]),sizeof(site)); n=site.argc;
        if (site.flags & RB_CALL_LITERAL) goto done;
        mode=w[0]==OP_YIELD ? RB_PROBE_YIELD : w[0]==OP_SUPER ? RB_PROBE_SUPER : (e->kind & Q_IMPLICIT) ? RB_PROBE_IMPLICIT : RB_PROBE_CALL;
        description=w[0]==OP_YIELD ? "yield" : w[0]==OP_SUPER ? "super" : "method";
        receiver=w[0]==OP_SEND ? w[2] : 0; key=site.selector; break;
    }
    case OP_ARRAY: n=w[3]; mode=RB_NO_INDEX; break;
    default: goto done;
    }
    /* Ordinary invocation and Array literals end with their contiguous MOVEs.
     * Probe their expressions before evaluating the receiver, as MRI does. */
    if (mode!=RB_PROBE_SUPER && mode!=RB_PROBE_YIELD) for (i=e->deps;i && c->p->status==RB_OK;i=q->links[i-1].next)
        (void)query_test(c,q,q->links[i-1].value,depth+1,0);
    if (!e->kind) for (i=0;i<n && c->p->status==RB_OK;++i) {
        uint32_t move=e->op_pc-4*(n-i);
        if (b->words[move]==OP_MOVE) (void)query_test(c,q,b->words[move+2],depth+1,0);
    }
    if (mode==RB_NO_INDEX || c->p->status!=RB_OK) goto done;
    recv=query_at(q,receiver);
    if (recv && recv->pad) {
        (void)query_test(c,q,receiver,depth+1,1); entry=recv->pad+4;
    }
    probe=temporaries(c,2);
    if (mode<=RB_PROBE_AT) emit(c,OP_CONST,probe,key,0);
    emit(c,OP_PROBE,probe,receiver,mode); q->miss=emit(c,OP_BRANCH_FALSE,probe,q->miss,0);
done:
    if (need_value && e->pad) {
        /* The same receiver span can run normally later, e.g. as an argument
         * of a send whose result is another queried receiver. */
        emit(c,OP_CONST,e->guard,q->truth,0);emit(c,OP_JUMP,0,entry,0);jump_target(c,e->pad,b->word_count);
        emit(c,OP_MOVE,e->guard,q->empty,0);
    }
    return description;
}
static uint32_t defined_expression(compiler *c) {
    c->has_query=1;
    parser *p=c->p; rb_code *b=c->code; query q={0},*outer=c->query; uint32_t result=literal(c,RB_NIL),id=region(c,RB_H_RESCUE);
    uint32_t skip,operand,text,caught,klass,yes,miss; int effects=c->effects; const char *desc;
    if (id==RB_NO_INDEX) return 0;
    b->handlers[id].start_pc=emit(c,OP_ENTER,id,0,0); skip=emit(c,OP_JUMP,0,0,0);
    q.base=c->temps; q.miss=RB_NO_INDEX; c->query=&q; next(p);
    if (take(p,'(')) {newlines(p); operand=expression(c,0); newlines(p); expect(p,')');}
    else operand=expression(c,0);
    c->query=NULL; jump_target(c,skip,b->word_count); q.empty=result;q.truth=constant(c,RB_TRUE);
    for (uint32_t i=0;i<q.capacity;++i) if (q.entries[i].pad) emit(c,OP_MOVE,q.entries[i].guard,result,0);
    desc=query_test(c,&q,operand,0,0);
    rb_mem(p->s,q.entries,(size_t)q.capacity*sizeof(*q.entries),0);
    rb_mem(p->s,q.links,rb_code_capacity(q.used)*sizeof(*q.links),0);
    rb_value message=p->status==RB_OK ? rb_string_new(p->s,desc,strlen(desc)) : RB_NIL;
    if (rb_type(message,RB_T_STRING)) rb_header_of(message)->flags|=RB_OBJ_FROZEN;
    text=literal(c,message);
    emit(c,OP_LEAVE,id,text,result); resolve_jumps(c,q.miss,b->word_count); emit(c,OP_LEAVE,id,result,result);
    b->handlers[id].entry_pc=b->word_count; caught=temp(c); yes=temp(c); emit(c,OP_CAUGHT,caught,id,0);
    klass=literal(c,p->s->core[RB_CORE_STANDARD_ERROR]); emit(c,OP_RESCUE_MATCH,yes,klass,caught);
    miss=emit(c,OP_BRANCH_FALSE,yes,0,0); emit(c,OP_RESCUE_BODY,id,0,0); emit(c,OP_LEAVE,id,result,result);
    jump_target(c,miss,b->word_count); emit(c,OP_RERAISE,id,0,0);
    b->handlers[id].resume_pc=b->word_count; c->handler=b->handlers[id].next; c->query=outer; c->effects=effects; c->void_value=0; return result;
}
static uint32_t prefix_loop(compiler *c) {
    parser *p=c->p;
    uint32_t previous=c->handler, outer=c->loop, id=region(c,RB_H_LOOP), test, skip, result;
    int invert=word(p,"until"), condition=c->condition;
    if (id==RB_NO_INDEX) return 0;
    c->loop=id; result=c->code->handlers[id].value_slot;
    emit(c,OP_LOOP_ENTER,id,0,0); c->code->handlers[id].start_pc=c->code->word_count;
    test=loop_test(c);
    c->condition=0;
    skip=emit(c,invert ? OP_BRANCH_TRUE : OP_BRANCH_FALSE,test,0,0);
    c->code->handlers[id].end_pc=c->code->word_count;
    (void)sequence(c,0); emit(c,OP_JUMP,0,c->code->handlers[id].start_pc,0);
    c->code->handlers[id].entry_pc=c->code->word_count;
    jump_target(c,skip,c->code->word_count); emit(c,OP_LOOP_LEAVE,id,0,0);
    c->code->handlers[id].resume_pc=c->code->word_count;
    if (word(p,"end")) next(p); else error(p,"end expected");
    c->handler=previous; c->loop=outer; c->condition=condition; c->void_value=0;
    return result;
}
static uint32_t protected_tail(compiler *c,uint32_t id,uint32_t body) {
    parser *p = c->p;
    uint32_t previous=c->code->handlers[id].next,result=temp(c);
    uint32_t outer_retry = c->retry, normal = RB_NO_INDEX;
    int void_value=c->void_value;
    if (word(p,"rescue") || word(p,"ensure")) c->effects|=CATCH_EFFECT;
    emit(c, OP_MOVE, result, body, 0);
    if (word(p, "rescue")) {
        c->code->handlers[id].kind |= RB_H_RESCUE;
        emit(c, OP_RESCUE_ELSE, id, 0, 0); normal = emit(c, OP_JUMP, 0, 0, 0);
        c->code->handlers[id].entry_pc = c->code->word_count;
        int rescue_void=1;
        while (p->status == RB_OK && word(p, "rescue")) {
            uint32_t caught = temp(c), matches = RB_NO_INDEX, miss;
            next(p); emit(c, OP_CAUGHT, caught, id, 0);
            do {
                uint32_t klass, yes = temp(c), branch;
                if (statement_end(p) || p->token == T_ARROW || word(p, "then"))
                    klass = literal(c, p->s->core[RB_CORE_STANDARD_ERROR]);
                else klass = expression(c, 0);
                emit(c, OP_RESCUE_MATCH, yes, klass, caught);
                branch = emit(c, OP_BRANCH_TRUE, yes, matches, 0); matches = branch;
                if (!take(p, ',')) break;
                newlines(p);
                if (statement_end(p) || p->token == T_ARROW || word(p, "then")) {
                    error(p, "rescue class expected after comma"); break;
                }
            } while (p->status == RB_OK);
            miss = emit(c, OP_JUMP, 0, 0, 0);
            while (p->status == RB_OK && matches != RB_NO_INDEX) {
                uint32_t link = c->code->words[matches+2];
                jump_target(c, matches, c->code->word_count); matches = link;
            }
            if (take(p, T_ARROW)) {
                uint32_t depth, index; rb_value symbol;
                if (!local_name(p)) { error(p, "rescue variable must be a local name"); break; }
                symbol = name(p);
                local_target(c,symbol,&depth,&index);
                next(p); emit(c,OP_SET,caught,depth,index);
            }
            if (word(p, "then")) next(p);
            else if (!take(p, ';')) error(p, "rescue header requires then or a separator");
            emit(c, OP_RESCUE_BODY, id, 0, 0); c->retry = id;
            body = sequence(c, 0); rescue_void &= c->void_value; c->retry = outer_retry;
            emit(c, OP_LEAVE, id, body, result); jump_target(c, miss, c->code->word_count);
        }
        emit(c, OP_RERAISE, id, 0, 0); jump_target(c, normal, c->code->word_count);
        if (word(p, "else")) { next(p); body = sequence(c, 0); void_value=c->void_value; emit(c, OP_MOVE, result, body, 0); }
        void_value &= rescue_void;
    } else if (word(p, "else")) error(p, "else requires rescue");
    emit(c, OP_LEAVE, id, result, result);
    if (word(p, "ensure")) {
        c->code->handlers[id].kind |= RB_H_ENSURE;
        c->code->handlers[id].end_pc = c->code->word_count;
        if (!(c->code->handlers[id].kind & RB_H_RESCUE))
            c->code->handlers[id].entry_pc = c->code->word_count;
        next(p); (void)sequence(c, 0); emit(c, OP_END_ENSURE, id, 0, 0);
    }
    if (!word(p, "end")) error(p, "end expected"); else next(p);
    c->code->handlers[id].resume_pc = c->code->word_count; c->handler = previous;
    c->void_value=void_value; return result;
}
static uint32_t protected_body(compiler *c) {
    uint32_t id=region(c,0); next(c->p);
    if (id==RB_NO_INDEX) return 0;
    c->code->handlers[id].start_pc=c->code->word_count;
    emit(c,OP_ENTER,id,0,0); return protected_tail(c,id,sequence(c,0));
}
/* A suffix introduces a parent after parsing its children. Only loop wrappers
 * claim free break/next/redo; an exception wrapper leaves their target alone. */
static int claim_loop_control(compiler *c,uint32_t *w,uint32_t first) {
    uint32_t op=w[0];
    if (op!=OP_BREAK && op!=OP_NEXT && !(op==OP_LOOP_CONTROL && w[2]==c->loop)) return 0;
    if (op!=OP_LOOP_CONTROL) {
        w[0]=OP_LOOP_CONTROL;
        w[3]=op==OP_BREAK ? RB_X_LOOP_BREAK : RB_X_LOOP_NEXT;
    }
    w[2]=first;
    return 1;
}
static void enclose(compiler *c,uint32_t first,uint32_t last,uint32_t start,uint32_t cut) {
    rb_code *b=c->code; rb_handler h=b->handlers[last]; uint32_t pc,i;
    memmove(b->handlers+first+1,b->handlers+first,(last-first)*sizeof(h));
    b->handlers[first]=h; c->handler=first;
    for (i=first+1;i<=last;++i) {
        rb_handler *child=&b->handlers[i]; child->next=child->next==h.next ? first : child->next+1;
    }
    for (pc=start;pc<cut;pc+=4) {
        uint32_t *w=b->words+pc,op=w[0];
        if (h.kind==RB_H_LOOP && claim_loop_control(c,w,first)) continue;
        if (op==OP_LOOP_CONTROL || op==OP_CAUGHT) { if (w[2]!=RB_NO_INDEX && w[2]>=first) ++w[2]; }
        else if (op==OP_ENTER || op==OP_LEAVE || op==OP_END_ENSURE || op==OP_RESCUE_ELSE ||
                 op==OP_RESCUE_BODY || op==OP_RERAISE || op==OP_RETRY || op==OP_LOOP_ENTER || op==OP_LOOP_LEAVE) {
            if (w[1]>=first) ++w[1];
        }
    }
}
static uint32_t rescue_modifier(compiler *c,uint32_t start,uint32_t first,uint32_t body) {
    rb_code *b=c->code; parser *p=c->p; uint32_t last=region(c,RB_H_RESCUE),cut=b->word_count;
    uint32_t result=temp(c),caught=temp(c),yes=temp(c),miss,klass,other;
    if (last==RB_NO_INDEX) return 0;
    enclose(c,first,last,start,cut);
    prefix_word(c,start,first+1,OP_ENTER,first); if (p->status!=RB_OK) return 0;
    b->handlers[first].start_pc=start; emit(c,OP_LEAVE,first,body,result);
    b->handlers[first].entry_pc=b->word_count; emit(c,OP_CAUGHT,caught,first,0);
    klass=literal(c,p->s->core[RB_CORE_STANDARD_ERROR]); emit(c,OP_RESCUE_MATCH,yes,klass,caught);
    miss=emit(c,OP_BRANCH_FALSE,yes,0,0); emit(c,OP_RESCUE_BODY,first,0,0);
    next(p); newlines(p); other=expression(c,0); emit(c,OP_LEAVE,first,other,result);
    jump_target(c,miss,b->word_count); emit(c,OP_RERAISE,first,0,0);
    b->handlers[first].resume_pc=b->word_count; c->handler=b->handlers[first].next; c->effects|=CATCH_EFFECT;
    return result;
}
static uint32_t block_clauses(compiler *c,uint32_t start,uint32_t first,uint32_t body) {
    rb_code *b=c->code; uint32_t last=region(c,0);
    if (last==RB_NO_INDEX) return 0;
    enclose(c,first,last,start,b->word_count);
    /* sequence begins with nil in a fresh temp (already nil at frame entry).
     * Its empty-body result stays nil. Keep every branch and default skip PC. */
    b->words[start]=OP_ENTER; b->words[start+1]=first; b->words[start+2]=b->words[start+3]=0;
    b->handlers[first].start_pc=start;
    return protected_tail(c,first,body);
}
/* Parse the body first for local classification; lay it out after the test
 * for execution. Move only unsealed words of this code, never a child code.
 * References in each completed span are local to that span (including its
 * one-past-end PC); enclosing forward jumps have yet to be patched. */
static void reverse_words(uint32_t *w,uint32_t a,uint32_t b) {
    while (a<b) { uint32_t v=w[a]; w[a++]=w[--b]; w[b]=v; }
}
static void test_first(rb_code *b,uint32_t start,uint32_t cut,uint32_t first,uint32_t middle,uint32_t leave) {
    uint32_t split=b->word_count,i;
    for (i=start;i<split-4;i+=4) {
        uint32_t *w=b->words+i,op=w[0];
        if (op==OP_JUMP || op==OP_BRANCH_TRUE || op==OP_BRANCH_FALSE) w[2]+=i<cut ? split-cut : start-cut;
    }
    for (i=first;i<b->handler_count;++i) {
        rb_handler *child=&b->handlers[i]; uint32_t delta=i<middle ? split-cut : start-cut;
        child->start_pc+=delta; child->resume_pc+=delta;
        if (child->entry_pc) child->entry_pc+=delta;
        if (child->end_pc) child->end_pc+=delta;
    }
    b->words[split-2]=leave;
    move_locations(b,start,cut,split,split-cut,start-cut);
    reverse_words(b->words,start,cut); reverse_words(b->words,cut,split); reverse_words(b->words,start,split);
}
static uint32_t guarded(compiler *c,uint32_t start,uint32_t first,uint32_t body) {
    rb_code *b=c->code; uint32_t result=temp(c),cut,middle=b->handler_count,test;
    int invert=word(c->p,"unless"),effects=c->effects;
    emit(c,OP_MOVE,result,body,0); cut=b->word_count;
    emit(c,OP_CONST,result,constant(c,RB_NIL),0); next(c->p); newlines(c->p);
    c->effects=0; test=expression(c,0); if (guard_truth(c,test)!=invert) c->effects|=effects;
    emit(c,invert ? OP_BRANCH_TRUE : OP_BRANCH_FALSE,test,0,0);
    if (c->p->status==RB_OK) test_first(b,start,cut,first,middle,b->word_count);
    c->void_value=0; return result;
}
static uint32_t modifier(compiler *c,uint32_t start,uint32_t first,int body_first) {
    rb_code *b=c->code; uint32_t cut=b->word_count,parent=c->handler,outer=c->loop;
    uint32_t middle,test,split,leave; int invert=word(c->p,"until");
    int reuse=body_first && !b->handlers[first].kind && b->handlers[first].start_pc==start;
    rb_handler h;
    if (reuse) {
        /* A bare begin has no rescue or ensure to run. Its ENTER and LEAVE
         * become the loop entry and backedge. Nested handler IDs stay put. */
        assert(b->words[start]==OP_ENTER && b->words[cut-4]==OP_LEAVE);
        for (uint32_t pc=start+4;pc<cut-4;pc+=4) claim_loop_control(c,b->words+pc,first);
        c->handler=first;
        b->handlers[first].kind=RB_H_LOOP;
        b->words[start]=OP_LOOP_ENTER;
        b->words[start+2]=1;
    } else {
        uint32_t last=region(c,RB_H_LOOP);
        if (last==RB_NO_INDEX) return 0;
        enclose(c,first,last,start,cut);
        emit(c,OP_LOOP_ENTER,first,(uint32_t)body_first,0);
    }
    h=b->handlers[first]; middle=b->handler_count;
    c->loop=first; c->free_redo=0; c->effects&=~FREE_EFFECT;
    next(c->p); newlines(c->p);
    test=expression(c,0); emit(c,invert ? OP_BRANCH_TRUE : OP_BRANCH_FALSE,test,0,0); split=b->word_count;
    c->handler=parent; c->loop=outer; c->void_value=0;
    if (c->p->status!=RB_OK) return 0;
    uint32_t body=start+(reuse ? 4u : 0u);
    leave=reuse ? split : split+4;
    test_first(b,body,cut,first+1,middle,leave);
    h.start_pc=start+4; h.end_pc=body+(split-cut); h.entry_pc=leave; h.resume_pc=leave+4;
    b->handlers[first]=h;
    if (reuse) {
        uint32_t *jump=b->words+leave-4;
        jump[0]=OP_JUMP; jump[1]=0; jump[2]=h.start_pc; jump[3]=0;
    } else emit(c,OP_JUMP,0,h.start_pc,0);
    emit(c,OP_LOOP_LEAVE,first,0,0);
    return h.value_slot;
}
/* The scalar prefix is already evaluated. Resolve its MOVE chain to a single
 * contiguous window, without imposing the call parser's argument limit. */
static uint32_t control_array(compiler *c, uint32_t tail, uint32_t count) {
    uint32_t base=temporaries(c,count),value=temp(c),i;
    if (c->p->status==RB_OK) for (i=count;i;--i) {
        uint32_t *dst=&c->code->words[tail+1]; tail=*dst; *dst=base+i-1;
    }
    emit(c,OP_ARRAY,value,base,count); return value;
}
static uint32_t control_value(compiler *c) {
    parser *p=c->p; uint32_t tail=0,count=0,vector=RB_NO_INDEX;
    if (statement_end(p) || p->token==')' || loop_word(p) || guard_word(p)) return literal(c,RB_NIL);
    for (;;) {
        int splat=take(p,'*'); uint32_t value=RB_NO_INDEX;
        if (splat) newlines(p);
        if (splat || (p->token!=T_DSTAR && !hash_label(p))) value=expression(c,0);
        if (!splat && (value==RB_NO_INDEX || p->token==T_ARROW)) {
            if (!count && vector==RB_NO_INDEX && hash_label(p)) error(p,"label cannot start a control value");
            value=hash_body(c,0,value);
            if (vector==RB_NO_INDEX) {
                if (!count) return value;
                vector=control_array(c,tail,count);
            }
            emit(c,OP_ARG_APPEND,vector,value,RB_APPEND_NONEMPTY_HASH); return vector;
        }
        if (splat) {
            value=converted_argument(c,value,0);
            if (vector==RB_NO_INDEX) vector=control_array(c,tail,count);
        }
        /* Copy a splat now: a later expression or conversion may mutate its
         * source. Only a lone ordinary operand keeps its own identity. */
        if (vector!=RB_NO_INDEX) emit(c,OP_ARG_APPEND,vector,value,(uint32_t)splat);
        else {
            if (!count && p->token!=',') return value;
            tail=emit(c,OP_MOVE,tail,value,0); ++count;
        }
        if (p->status!=RB_OK || !take(p,',')) break;
        newlines(p);
    }
    return vector==RB_NO_INDEX ? control_array(c,tail,count) : vector;
}
static uint32_t definition(compiler *c) {
    parser *p=c->p; uint32_t result=0;
    int module=word(p,"module"), klass=word(p,"class") || module, single=0; rb_code *child;
    uint32_t selector, superclass=0, flags=RB_META_CLASS;
    compiler *at;
    next(p);
    if (klass && !module && take(p,T_SHL)) { single=1; flags|=RB_CLASS_SINGLETON; superclass=expression(c,0); }
    if (klass && !single) for (at=c;at;at=at->outer)
        if (at->code->flags & C_METHOD) error(p,"class definition in method body");
    if (klass && !single && (p->token!=T_ID || !upper(p->source[p->start]) || method_suffix(p) || keyword(p)))
        error(p,"class name must be a constant identifier");
    if (p->status!=RB_OK) return 0;
    /* The name is rooted in the containing code before nested compilation. */
    if (!klass && p->token==T_ID && peek_token(p)=='.') {
        uint32_t depth,index; rb_value symbol=name(p);
        superclass=temp(c); single=1;
        if (word(p,"self")) emit(c,OP_SELF,superclass,0,0);
        else if (upper(p->source[p->start])) emit(c,OP_CONSTANT,superclass,constant(c,symbol),0);
        else if (local_find(c,symbol,&depth,&index)) emit(c,OP_GET,superclass,depth,index);
        else { uint32_t self=temp(c); emit(c,OP_SELF,self,0,0); superclass=invocation(c,self,constant(c,symbol),NULL,0,1); }
        next(p); expect(p,'.'); selector=method_name(c);
    } else selector=single ? 0 : method_name(c);
    if (klass) {
        if (module) flags|=RB_CLASS_MODULE;
        if (!single && !module && take(p,'<')) { newlines(p); superclass=expression(c,0); flags|=RB_CLASS_SUPER; }
        if (!take(p,';')) error(p,"class header requires a separator");
    }
    if (p->status!=RB_OK) return 0;
    child=nested(c,klass ? C_CLASS : C_METHOD,0,!klass || single);
    result=temp(c);
    if (child) {
        uint32_t body=constant(c,rb_heap_value(child));
        if (klass) {
            rb_class_site site={selector,body,superclass,flags};
            emit(c,OP_CLASS_EXT,result,metadata(c,&site),0);
        } else if (single) {
            rb_site site={selector,superclass,body,RB_META_SINGLE_DEF};
            emit(c,OP_DEF_EXT,result,metadata(c,&site),0);
        } else emit(c,OP_DEF,result,selector,body);
    }
    c->void_value=0; return result;
}
/* Evaluate all target receivers first, then unpack a snapshot of the RHS
 * before publishing any writes. OP_PART shares block parameter semantics. */
static uint32_t parallel_assign(compiler *c) {
    struct target { uint32_t key,index,value,recv,args[129],argc; int token; };
    parser *p=c->p;
    struct target *items=NULL;
    uint32_t n=0,rest=RB_NO_INDEX,answer=0;
    do {
        newlines(p);
        if (p->token=='=') break;
        if (n==RB_PARAMETER_LIMIT) { p->status=RB_LIMIT; break; }
        struct target *next_items=rb_mem(p->s,items,n*sizeof(*items),(n+1)*sizeof(*items));
        if (!next_items) { p->status=RB_OOM; break; }
        items=next_items; memset(items+n,0,sizeof(*items));
        struct target *t=&items[n++];
        if (take(p,'*')) {
            if (rest!=RB_NO_INDEX) error(p,"multiple rest targets");
            rest=n-1;
        }
        int token=p->token;
        if (token!=T_IVAR && token!=T_GLOBAL && (token!=T_ID || keyword(p))) {
            error(p,"assignment target expected"); break;
        }
        rb_value sym=name(p);
        int suffix=peek_token(p);
        t->token=token;
        if (suffix=='[' || suffix=='.') {
            t->token=OP_SEND; t->recv=temp(c);
            uint32_t depth=0,index=0;
            if (token==T_IVAR) emit(c,OP_IVAR_GET,t->recv,constant(c,sym),0);
            else if (local_find(c,sym,&depth,&index)) emit(c,OP_GET,t->recv,depth,index);
            else { error(p,"unsupported receiver"); break; }
            next(p);
            if (take(p,'[')) {
                t->key=constant(c,rb_intern(p->s,"[]=",3));
                t->argc=argument_list(c,']',t->args);
            } else {
                expect(p,'.'); t->key=setter_symbol(c); next(p);
            }
        } else {
            if (token==T_ID && local_name(p)) local_target(c,sym,&t->key,&t->index);
            else {
                if (token==T_ID) {
                    if (!upper(p->source[p->start]) || control_context(c,C_METHOD)) error(p,"invalid constant assignment");
                    t->token=T_SCOPE;
                }
                t->key=constant(c,sym);
            }
            next(p);
        }
    } while (p->status==RB_OK && take(p,','));
    expect(p,'='); newlines(p);
    if (p->status==RB_OK) {
        answer=control_value(c);
        uint32_t ary=converted_argument(c,answer,3);
        uint32_t pre=rest<n ? rest : n,post=rest<n ? n-rest-1 : 0;
        for (uint32_t i=0;i<n;++i) {
            unsigned mode=i<rest ? 0 : i==rest ? 1 : 2;
            items[i].value=temp(c);
            emit(c,OP_PART,items[i].value,ary,mode|(pre<<2)|(post<<10)|((i>rest ? i-rest-1 : i)<<18));
        }
        for (uint32_t i=0;i<n && p->status==RB_OK;++i) {
            struct target *t=&items[i];
            if (t->token==OP_SEND) {
                t->args[t->argc++]=t->value;
                invocation(c,t->recv,t->key,t->args,t->argc,0);
            } else if (t->token==T_GLOBAL || t->token==T_SCOPE)
                emit(c,OP_NAMED,t->value,t->key,t->token==T_GLOBAL ? RB_GLOBAL_WRITE : RB_CONSTANT_WRITE);
            else emit(c,t->token==T_IVAR ? OP_IVAR_SET : OP_SET,t->value,t->key,t->index);
        }
    }
    if (items) rb_mem(p->s,items,n*sizeof(*items),0);
    return answer;
}

static int parallel_start(parser *p) {
    if (p->token!=T_IVAR && p->token!=T_GLOBAL && (p->token!=T_ID || keyword(p))) return 0;
    size_t pos=p->position;
    while (pos<p->size && horizontal(p->source[pos])) ++pos;
    if (pos==p->size || (p->source[pos]!=',' && p->source[pos]!='[' && p->source[pos]!='.')) return 0;
    parser q=*p; next(&q);
    if (q.token=='.') {
        next(&q);
        if (q.token!=T_ID) return 0;
        next(&q);
    } else if (q.token=='[' && q.start==p->position) {
        unsigned depth=1;
        do {
            next(&q);
            if (q.status!=RB_OK || q.token==T_EOF) { p->status=q.status; return 0; }
            if (q.token=='[') ++depth;
            if (q.token==']') --depth;
        } while (depth);
        next(&q);
    }
    p->status=q.status;
    return q.token==',';
}

static uint32_t bare_statement(compiler *c) {
    parser *p=c->p; uint32_t result=0;
    c->void_value=0;
    if (parallel_start(p)) result=parallel_assign(c);
    else if (word(p,"def")) result=definition(c);
    else if (word(p,"alias") || word(p,"undef")) {
        int alias=word(p,"alias"); uint32_t first,second=0;
        next(p);
        do {
            if (p->token==T_SYMBOL) { first=constant(c,rb_intern(p->s,p->source+p->start+1,p->length-1)); next(p); }
            else first=method_name(c);
            if (alias) {
                if (p->token==T_SYMBOL) { second=constant(c,rb_intern(p->s,p->source+p->start+1,p->length-1)); next(p); }
                else second=method_name(c);
            }
            result=temp(c); emit(c,alias ? OP_ALIAS : OP_UNDEF,result,first,second);
            result=literal(c,RB_NIL);
        } while (!alias && take(p,','));
    } else if (word(p, "retry")) {
        if (c->retry == RB_NO_INDEX) error(p, "retry outside a rescue body");
        next(p); emit(c, OP_RETRY, c->retry, 0, 0); c->void_value=1;
    } else if (word(p,"redo")) {
        if (!c->block_body && c->loop==RB_NO_INDEX) c->effects|=FREE_EFFECT;
        next(p); emit(c,OP_LOOP_CONTROL,0,c->loop,RB_X_LOOP_REDO); c->void_value=1;
    } else if (word(p, "return") || word(p, "break") || word(p, "next")) {
        unsigned op = word(p, "return") ? OP_RETURN : (word(p, "break") ? OP_BREAK : OP_NEXT);
        if (op==OP_RETURN && (c->code->flags & C_PROC)) c->effects|=CATCH_EFFECT;
        if (op==OP_BREAK && c->loop==RB_NO_INDEX) c->effects|=FREE_EFFECT;
        next(p); result=control_value(c);
        if (op!=OP_RETURN && c->loop!=RB_NO_INDEX)
            emit(c,OP_LOOP_CONTROL,result,c->loop,op==OP_BREAK ? RB_X_LOOP_BREAK : RB_X_LOOP_NEXT);
        else emit(c, op, result, 0, 0);
        c->void_value=1;
    } else result = parsed_expression(c, 0);
    return result;
}
static uint32_t statement(compiler *c) {
    parser *p=c->p; uint32_t start=c->code->word_count,first=c->code->handler_count,chain=0;
    int begins=word(p,"begin"),previous=c->free_redo,effects=c->effects; uint32_t result;
    source_location(c);
    c->free_redo=c->effects=0; result=bare_statement(c);
    while (p->status==RB_OK && (loop_word(p) || guard_word(p))) {
        /* Only a bare begin immediately before its first modifier is post-test.
         * A send/operator after end has emitted words past the region. */
        int body_first=!chain && begins && c->code->handlers[first].resume_pc==c->code->word_count;
        if (++chain>64) { error(p,"modifier nesting limit exceeded"); break; }
        result=loop_word(p) ? modifier(c,start,first,body_first) : guarded(c,start,first,result);
    }
    c->free_redo|=previous; c->effects|=effects; return result;
}
static uint32_t sequence(compiler *c, int brace) {
    parser *p = c->p;
    uint32_t result = literal(c, RB_NIL);
    int void_value=0;
    if (++p->depth > 64) { error(p, "parser nesting limit exceeded"); --p->depth; return result; }
    while (p->status == RB_OK && p->token != T_EOF && !(brace && p->token == '}') &&
           !word(p, "end") && !word(p, "ensure") && !word(p, "else") && !word(p, "elsif") && !word(p, "rescue") && !word(p,"when")) {
        if (take(p, ';')) continue;
        result=statement(c); void_value=c->void_value;
        if (!statement_end(p)) error(p, "statement separator expected");
        rb_gc_poll(p->s);
    }
    --p->depth; c->void_value=void_value; return result;
}
rb_status rb_compile_diagnostic(rb_state *s,rb_value source,rb_binding *binding,rb_value filename,
                                int64_t first_line,rb_code **out,size_t *error_offset) {
    parser p;
    compiler c;
    rb_string *text;
    rb_handle source_root, binding_root;
    rb_status status;
    uint32_t result;
    *out = NULL;
    if (!rb_type(source, RB_T_STRING)) return rb_fail(s, RB_CORE_TYPE_ERROR, "source must be String");
    if (((rb_string *)rb_header_of(source))->length>RB_SOURCE_LIMIT) return RB_LIMIT;
    memset(&p, 0, sizeof(p)); memset(&c, 0, sizeof(c)); p.s = s; c.p = &p; c.binding = binding;
    p.filename=filename; p.first_line=first_line; p.error_offset=error_offset;
    c.handler = c.retry = c.loop = RB_NO_INDEX;
    status = rb_scope_open(s, &p.roots);
    if (status != RB_OK) return status;
    status = rb_handle_push(&p.roots, source, &source_root);
    if (status==RB_OK && filename!=RB_NIL) status=rb_handle_push(&p.roots,filename,&source_root);
    if (status == RB_OK && binding)
        status = rb_handle_push(&p.roots, rb_heap_value(binding), &binding_root);
    if (status != RB_OK) {
        rb_scope_close(&p.roots); return status;
    }
    text = (rb_string *)rb_header_of(source); p.source = (const char *)text->bytes; p.size = text->length;
    string_directives(&p);
    c.code = new_code(&p);
    if (c.code) {
        /* Snapshot visible Binding names even if this source never reads them:
         * a later Binding from an escaped body may. binding_cells attaches the
         * existing closed cells before execution and commits only new names. */
        if (binding) {
            rb_table *names=binding->dynamic_locals; uint32_t i;
            for (i=0;i<names->used && p.status==RB_OK;++i)
                if (names->pairs[i].key!=RB_UNDEF) append_value(&c,&c.code->local_names,&c.code->local_count,names->pairs[i].key);
        }
        next(&p); result = sequence(&c, 0);
        if (p.token != T_EOF) error(&p, "unexpected closing token");
        emit(&c, OP_FINISH, result, 0, 0); finish(&c,RB_NO_INDEX);
        if (c.free_redo) error(&p,"redo outside a loop or block");
    }
    status = rb_scope_close(&p.roots);
    if (p.status == RB_OK) p.status = status;
    *out = p.status == RB_OK ? c.code : NULL;
    return p.status;
}
rb_status rb_compile_named(rb_state *s,rb_value source,rb_binding *binding,rb_value filename,int64_t first_line,rb_code **out) {
    return rb_compile_diagnostic(s,source,binding,filename,first_line,out,NULL);
}
rb_status rb_compile_text(rb_state *s,rb_value source,rb_binding *binding,rb_code **out) {
    return rb_compile_named(s,source,binding,RB_NIL,1,out);
}
