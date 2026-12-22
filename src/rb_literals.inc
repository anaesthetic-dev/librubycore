/* Literal compiler; all embedded expressions use the enclosing compiler and
 * its parse-order local table. Offsets refer to the rooted source String. */
static int horizontal(char c) { return c==' ' || c=='\t' || c=='\r'; }
static int directive_token(const char *s,size_t *pos,size_t end,const char *token) {
    size_t i=*pos;
    while (i<end && horizontal(s[i])) ++i;
    while (*token) {
        if (i==end) return 0;
        unsigned char ch=(unsigned char)s[i++];
        if ((ch=='-' ? '_' : upper(ch) ? ch+'a'-'A' : ch)!=*token++) return 0;
    }
    while (i<end && horizontal(s[i])) ++i;
    *pos=i; return 1;
}
static void string_directives(parser *p) {
    const char *s=p->source;
    size_t i=0;
    /* Only leading comment lines participate. Leave the lexer position
     * untouched so locations and heredoc offsets still refer to the source. */
    while (i<p->size) {
        size_t a,b;
        int emacs;
        while (i<p->size && (horizontal(s[i]) || s[i]=='\n')) ++i;
        if (i==p->size || s[i++]!='#') break;
        while (i<p->size && horizontal(s[i])) ++i;
        a=i;
        while (i<p->size && s[i]!='\n') ++i;
        b=i;
        while (b>a && horizontal(s[b-1])) --b;
        emacs=b-a>=6 && !memcmp(s+a,"-*-",3) && !memcmp(s+b-3,"-*-",3);
        if (emacs) { a+=3; b-=3; }
        while (a<b) {
            size_t at=a;
            while (a<b && (!emacs || s[a]!=';')) ++a;
            if (directive_token(s,&at,a,"frozen_string_literal") && directive_token(s,&at,a,":")) {
                if (directive_token(s,&at,a,"true")) { if (at==a) p->frozen_strings=1; }
                else if (directive_token(s,&at,a,"false") && at==a) p->frozen_strings=0;
            }
            if (a<b) ++a;
        }
    }
}
static int hex_digit(unsigned char ch) {
    return digit(ch) ? ch-'0' : ch>='a' && ch<='f' ? ch-'a'+10 : ch>='A' && ch<='F' ? ch-'A'+10 : -1;
}
static unsigned utf8(unsigned char *p,uint32_t u) {
    if (u<128) {p[0]=(unsigned char)u;return 1;}
    if (u<2048) {p[0]=(unsigned char)(192|(u>>6));p[1]=(unsigned char)(128|(u&63));return 2;}
    unsigned n=u<=65535 ? 3u : 4u,i=n;
    while (--i) {p[i]=(unsigned char)(128|(u&63));u>>=6;} p[0]=(unsigned char)((n==3 ? 224 : 240)|u);return n;
}
static rb_value text_piece(parser *p,size_t from,size_t end,int quote,int label,unsigned indent) {
    rb_value v=rb_string_new(p->s,p->source+from,end-from);
    if (v==RB_UNDEF) {p->status=RB_OOM;return v;}
    rb_string *s=(rb_string *)rb_header_of(v); unsigned char *bytes=s->bytes; uint32_t i=0,out=0,n=s->length;
    while (i<n && p->status==RB_OK) {
        if (indent && from+i && p->source[from+i-1]=='\n') {
            unsigned col=0; while(i<n && (bytes[i]==' ' || bytes[i]=='\t')) {
                unsigned next_col=bytes[i]==' ' ? col+1 : (col+8)&~7u; if (next_col>indent) break; col=next_col; ++i;
            }
            if (i==n) break;
        }
        unsigned ch=bytes[i++];
        if (ch=='\r' && i<n && bytes[i]=='\n') continue;
        if (ch=='\\' && i<n && quote) {
            ch=bytes[i++];
            if (quote=='\'') {if (ch!='\\' && ch!='\'') bytes[out++]='\\';}
            else if (ch=='\n') continue;
            else if (ch=='\r' && i<n && bytes[i]=='\n') {++i;continue;}
            else if (ch>='0' && ch<='7') {
                ch-='0'; for (unsigned k=1;k<3 && i<n && bytes[i]>='0' && bytes[i]<='7';++k) ch=ch*8+bytes[i++]-'0';
            } else if (ch=='x') {
                if (i==n || hex_digit(bytes[i])<0) {error(p,"hexadecimal digit expected");break;}
                ch=(unsigned)hex_digit(bytes[i++]); if (i<n && hex_digit(bytes[i])>=0) ch=ch*16+(unsigned)hex_digit(bytes[i++]);
            } else if (ch=='u') {
                int braces=i<n && bytes[i]=='{'; if (braces) ++i;
                for (;;) {
                    unsigned count=0,u=0;
                    if (braces) {while (i<n && (bytes[i]==' ' || bytes[i]=='\t')) ++i; if (i<n && bytes[i]=='}') {++i;break;}}
                    while (i<n && hex_digit(bytes[i])>=0 && count<(braces ? 6u : 4u)) {u=u*16+(unsigned)hex_digit(bytes[i++]);++count;}
                    if (!count || (!braces && count!=4) || u>0x10ffff || (u>=0xd800 && u<=0xdfff) ||
                        (braces && (i==n || (bytes[i]!=' ' && bytes[i]!='\t' && bytes[i]!='}')))) {error(p,"invalid Unicode escape");break;}
                    out+=utf8(bytes+out,u); if (!braces) break;
                }
                continue;
            } else {
                static const char names[]="abefnrstv"; static const unsigned char vals[]={7,8,27,12,10,13,32,9,11};
                const char *at=ch ? strchr(names,(int)ch) : NULL; if (at) ch=vals[at-names];
            }
        }
        bytes[out++]=(unsigned char)ch;
    }
    s->length=out; return label ? rb_intern(p->s,(const char *)bytes,out) : v;
}
static uint32_t text_body(compiler *c,size_t from,size_t end,int quote,int label,unsigned indent) {
    parser *p=c->p; size_t i=from; uint32_t tail=0,count=0,result,base,j;
    while (quote=='"' && i<end && p->status==RB_OK) {
        if (p->source[i]=='\\') {i+=i+1<end ? 2u : 1u;continue;}
        if (p->source[i]!='#' || i+1==end || p->source[i+1]!='{') {++i;continue;}
        if (i!=from) {uint32_t piece=literal(c,text_piece(p,from,i,quote,0,indent));tail=emit(c,OP_MOVE,tail,piece,0);++count;}
        parser saved=*p; uint32_t expr,text=temp(c); rb_status status; int condition=c->condition;
        p->position=i+2; p->heredoc_end=0; c->condition=0; next(p); expr=sequence(c,1);
        if (p->token!='}' || p->position>end) error(p,"unterminated interpolation");
        from=i=p->position; status=p->status; *p=saved; p->status=status; c->condition=condition;
        emit(c,OP_STRINGIFY,text,expr,0); emit(c,OP_STRINGIFY,text,expr,1);
        tail=emit(c,OP_MOVE,tail,text,0); ++count;
    }
    if (p->status!=RB_OK) return 0;
    if (!count) {
        rb_value value=text_piece(p,from,end,quote,label,indent);
        if (p->status==RB_OK && !label && p->frozen_strings) {
            const rb_string *text=(const rb_string *)rb_header_of(value);
            value=rb_frozen_string(p->s,text,rb_hash_string_code(text));
            if (value==RB_UNDEF) p->status=RB_OOM;
        }
        return literal(c,value);
    }
    if (from!=end) { uint32_t piece=literal(c,text_piece(p,from,end,quote,0,indent));tail=emit(c,OP_MOVE,tail,piece,0);++count; }
    base=temporaries(c,count); result=temp(c);
    if (p->status==RB_OK) for (j=count;j;--j) {uint32_t *dst=&c->code->words[tail+1];tail=*dst;*dst=base+j-1;}
    emit(c,OP_TEXT_JOIN,result,base,count); if (label) emit(c,OP_INTERN_TEXT,result,result,0);
    c->void_value=0; return result;
}
static uint32_t quoted_text(compiler *c,int label) {
    parser *p=c->p; return text_body(c,p->start+1+(p->token==T_QUOTED_SYMBOL),p->position-1-(p->token==T_QUOTED_LABEL),p->quote,label,0);
}
static uint32_t heredoc(compiler *c) {
    parser *p=c->p; const char *s=p->source; size_t i=p->position,name_at,n,line,from,at;
    int squiggly=i<p->size && s[i]=='~',indent=squiggly || (i<p->size && s[i]=='-'),q=0; unsigned minimum=UINT_MAX;
    if (indent) ++i;
    if (i<p->size && (s[i]=='\'' || s[i]=='"')) q=s[i++];
    name_at=i;
    while (i<p->size && (alpha(s[i]) || digit(s[i]) || s[i]=='_')) ++i;
    n=i-name_at;
    if (!n || (q && (i==p->size || s[i++]!=q))) {error(p,"heredoc delimiter expected");return 0;}
    p->position=i; line=i; while (line<p->size && s[line]!='\n') ++line;
    from=p->heredoc_end && p->heredoc_line==line ? p->heredoc_end : line+1;
    for (at=from;at<p->size;) {
        size_t left=at,right; while (at<p->size && s[at]!='\n') ++at; right=at;
        if (right>left && s[right-1]=='\r') --right;
        unsigned col=0;
        if (indent) while (left<right && (s[left]==' ' || s[left]=='\t')) {col=s[left++]==' ' ? col+1 : (col+8)&~7u;}
        if (right-left==n && !memcmp(s+left,s+name_at,n)) {
            size_t end=left; while (end>from && s[end-1]!='\n') --end;
            p->heredoc_line=line; p->heredoc_end=at+(at<p->size);
            return text_body(c,from,end,q=='\'' ? 0 : '"',0,squiggly ? minimum : 0);
        }
        if (left<right && col<minimum) minimum=col;
        if (at<p->size) ++at;
    }
    error(p,"heredoc terminator not found"); return 0;
}
