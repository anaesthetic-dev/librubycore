/* Builder-only pass. Keep ordinary quads for sealing, the image and WIDE.
 * A temporary may occur in both a setter and its enclosing expression, or
 * twice in a compound assignment. Only fold a definition with one consumer.
 * Headers and defined? dependency programs retain their original layout. */
static int pc_operand(const uint32_t *w) {
    return rb_b_shift(w[0],w[3])==2;
}
/* Only single-use scalar temporaries qualify. Never lift mutable scratch
 * slots such as a case cursor or an interpolated string accumulator. */
typedef struct prologue { uint32_t loads[32][4],count; } prologue;
static uint32_t lift_scalar(prologue *p,rb_code *b,const uint32_t *load,int dedup) {
    uint32_t i;
    if ((!b->handler_count && !(b->flags & (C_METHOD|C_PROC))) ||
        rb_is_heap(b->constants[load[2]])) return RB_NO_INDEX;
    if (dedup) for (i=0;i<p->count;++i)
        if (p->loads[i][0]==OP_CONST && p->loads[i][2]==load[2]) return p->loads[i][1];
    if (p->count==sizeof(p->loads)/sizeof(*p->loads)) return RB_NO_INDEX;
    memcpy(p->loads[p->count++],load,sizeof(*p->loads));
    return load[1];
}
/* Start at a borrowed text literal and follow single-use receiver links.
 * Only the resolved String addition leaf can create or reuse private storage. */
static void text_chain(rb_code *b, uint32_t producer, uint32_t consumer) {
    rb_site first,last;
    memcpy(&first,b->metadata+producer,sizeof(first));
    if (!(first.flags&(RB_ARGS_TEXT|RB_TEXT_CONSUME)) || first.argc!=1) return;
    memcpy(&last,b->metadata+consumer,sizeof(last));
    if ((last.flags&~RB_ARGS_TEXT) || last.argc!=1 || first.selector!=last.selector) return;
    first.flags|=RB_TEXT_PRODUCE; last.flags|=RB_TEXT_CONSUME;
    memcpy(b->metadata+producer,&first,sizeof(first));
    memcpy(b->metadata+consumer,&last,sizeof(last));
}
static rb_status fold_operands(compiler *c) {
    rb_state *s=c->p->s; rb_code *b=c->code;
    uint32_t i,j,n=b->word_count,slots=b->register_count,*w=b->words,*map,*refs;
    uint32_t used=0;
    /* Preserve both the decomposition scratch and the body entry nil. */
    uint32_t prefix=w[0]==OP_DECOMPOSE ? 8u : 4u;
    int scratch;
    int fresh=(b->flags&(C_METHOD|C_PROC)) && !b->handler_count && !(b->h.flags&RB_CODE_REDO_CATCH);
    int compact_ok=fresh && slots<=256;
    uint8_t fresh_nil[256];
    prologue p;
    p.count=0;
    size_t bytes=(n/4+slots+1)*sizeof(*map);
    map=rb_mem(s,NULL,0,bytes);
    if (!map) return RB_OOM;
    memset(map,0,bytes); refs=map+n/4;
    if (compact_ok) memset(fresh_nil,0,slots);
    /* The map first marks block entries. Nothing moves across a join. */
    for (i=0;i<n;i+=4) {
        uint32_t op=w[i];
        unsigned mask=register_mask(op,w[i+3]);
        if (pc_operand(w+i)) {
            if (w[i+2]>=n || (w[i+2]&3u)) goto invalid;
            if (w[i+2]<=i) { fresh=0; compact_ok=0; }
            ++map[w[i+2]/4];
        }
        if (op==OP_LOOP_CONTROL || op==OP_OUTER_REDO) { fresh=0; compact_ok=0; }
        if (op==OP_CASE_NEXT || op==OP_KEY_INIT || op==OP_FORWARD || op==OP_KEY_FORWARD ||
            op==OP_AUTOSPLIT || op==OP_PROBE || op==OP_RANGE || op==OP_RANGE_COMPARE || (op==OP_DECOMPOSE && i))
            compact_ok=0;
        for (j=0;j<3;++j) if (mask&(1u<<j)) {
            if (w[i+1+j]>slots) goto invalid;
            if (op==OP_MOVE && !j) refs[w[i+1+j]]|=TEMP;
            else ++refs[w[i+1+j]];
        }
    }
    for (i=0;i<b->handler_count;++i) {
        rb_handler *h=b->handlers+i;
        if (h->resume_pc>=n || h->entry_pc>=n || h->start_pc>=n || h->end_pc>=n) goto invalid;
        ++map[h->resume_pc/4]; ++map[h->entry_pc/4]; ++map[h->start_pc/4]; ++map[h->end_pc/4];
    }
    for (i=0;i<b->metadata_bytes;i+=sizeof(rb_site)) {
        rb_site site; memcpy(&site,b->metadata+i,sizeof(site));
        if (site.flags & (RB_META_PARAMETER|RB_META_LINE)) continue;
        if (site.flags & RB_META_CLASS) {
            if (site.flags & (RB_CLASS_SUPER|RB_CLASS_SINGLETON)) ++refs[site.argc];
            continue;
        }
        if (site.flags & RB_META_SINGLE_DEF) { ++refs[site.args]; continue; }
        if (site.args>slots || site.argc>slots-site.args) goto invalid;
        for (j=0;j<site.argc;++j) ++refs[site.args+j];
    }
    /* The leading nil has no reader in a nonempty sequence. Retain it
     * at the redo entry and borrow its register only when proven unused. */
    scratch=w[0]==OP_CONST && !(s->flags&RB_COMPILE_PRELUDE) && w[1]==b->local_count &&
        b->constants[w[2]]==RB_NIL && refs[b->local_count]==1;
    /* A short-circuit value used only by a final test needs no copies.
     * Redirect the taken edge to its known outcome and test the RHS on
     * fallthrough. Put the branch at the first MOVE so a preceding && or
     * || can feed it on the next backwards iteration. */
    for (i=n-8;i>=8;i-=4) {
        uint32_t op=w[i],end=w[i+2],result=w[i-3],target;
        if ((op!=OP_BRANCH_TRUE && op!=OP_BRANCH_FALSE) || w[i-4]!=OP_MOVE ||
            w[i-2]!=w[i+1] || map[i/4] || end<i+8 || end+4>=n || map[end/4]!=1 ||
            w[end-4]!=OP_MOVE || w[end-3]!=result || w[end+1]!=result ||
            (w[end]!=OP_BRANCH_TRUE && w[end]!=OP_BRANCH_FALSE) || refs[result]!=(TEMP|1u)) continue;
        target=w[end]==op ? w[end+2] : end+4;
        ++map[target/4]; --map[end/4];
        w[i-4]=op; w[i-3]=w[i+1]; w[i-2]=target;
        --refs[w[i+1]]; refs[result]=RB_NO_INDEX;
        w[end+1]=w[end-2];
        w[i]=w[end-4]=OP_COUNT;
    }
    /* A statement list or conditional can discard its result. Its nil
     * initialization and MOVE destinations then have no reader. Keep every
     * RHS, including calls, assignments and nonlocal transfers. */
    for (i=prefix;i<n;i+=4) if (w[i]==OP_CONST && (refs[w[i+1]]&~TEMP)==1 &&
        b->constants[w[i+2]]==RB_NIL) {
        refs[w[i+1]]=RB_NO_INDEX; w[i]=OP_COUNT;
    }
    for (i=4;i<n;i+=4) if (w[i]==OP_MOVE && refs[w[i+1]]==RB_NO_INDEX) {
        --refs[w[i+2]]; w[i]=OP_COUNT;
    }
    for (i=4;i<n;i+=4) {
        uint32_t *ins=w+i,a=ins[1];
        if ((ins[0]==OP_BRANCH_FALSE || ins[0]==OP_BRANCH_TRUE) && !map[i/4] &&
            w[i-4]==OP_GET && w[i-3]==a && !w[i-2] && refs[a]==2) {
            ins[1]=w[i-1]; w[i-4]=OP_COUNT; refs[a]=RB_NO_INDEX;
        } else if (ins[0]==OP_SET && i>=8 && !map[i/4] && w[i-4]==OP_CONST &&
                   w[i-3]==a && refs[a]==2) {
            uint32_t reg=lift_scalar(&p,b,w+i-4,1);
            if (reg!=RB_NO_INDEX) {
                if (reg!=a) refs[a]=RB_NO_INDEX;
                ins[1]=reg; w[i-4]=OP_COUNT;
            }
        } else if (ins[0]==OP_IVAR_SET && !map[i/4]) {
            if (w[i-4]==OP_GET && !w[i-2] && w[i-3]==a && refs[a]==2) {
                ins[1]=w[i-1]; w[i-4]=OP_COUNT; refs[a]=RB_NO_INDEX;
            } else if (i>=8 && w[i-4]==OP_CONST && w[i-3]==a &&
                       (refs[a]==2 || (refs[a]==3 && i+4<n && !map[i/4+1] && w[i+4]==OP_FINISH && w[i+5]==a))) {
                uint32_t reg=lift_scalar(&p,b,w+i-4,1);
                if (reg!=RB_NO_INDEX) {
                    if (reg!=a) {
                        if (refs[a]==3) w[i+5]=reg;
                        refs[a]=RB_NO_INDEX;
                    }
                    ins[1]=reg; w[i-4]=OP_COUNT;
                }
            }
        } else if (ins[0]==OP_ARG_CONVERT && ins[3]==1 && i+4<n && !map[i/4] && !map[i/4+1] &&
                   w[i-4]==OP_GET && !w[i-2] && w[i-3]==ins[2] &&
                   w[i+4]==OP_ARG_CHECK && w[i+5]==a && w[i+6]==ins[2] && w[i+7]==1 &&
                   refs[ins[2]]==3) {
            refs[ins[2]]=RB_NO_INDEX; w[i-4]=OP_COUNT;
            ins[2]=w[i+6]=w[i-1];
        } else if (ins[0]==OP_YIELD && !map[i/4] && w[i-4]==OP_GET &&
                   !w[i-2] && refs[w[i-3]]==2) {
            rb_site site;
            memcpy(&site,b->metadata+ins[2],sizeof(site));
            if (site.flags==RB_META_YIELD && site.argc==1 && site.args==w[i-3]) {
                refs[site.args]=RB_NO_INDEX; w[i-4]=OP_COUNT;
                site.args=w[i-1]; memcpy(b->metadata+ins[2],&site,sizeof(site));
            }
        } else if (ins[0]==OP_SEND) {
            rb_site site;
            memcpy(&site,b->metadata+ins[3],sizeof(site));
            if (!(site.flags&~1u) && site.argc<=1) {
                /* Only a second pure load may separate receiver and send.
                 * The argument and receiver must already have been evaluated. */
                for (j=i;j>=8 && i-j<=4 && !map[j/4];j-=4) {
                    uint32_t *load=w+j-4,r=load[1];
                    if (load[0]!=OP_GET && load[0]!=OP_CONST) break;
                    if (r<b->local_count || refs[r]!=2) continue;
                    if (r==ins[2]) {
                        if (load[0]==OP_GET) {
                            if (load[2]) continue;
                            ins[2]=load[3]; refs[r]=RB_NO_INDEX; load[0]=OP_COUNT;
                        } else {
                            uint32_t reg=lift_scalar(&p,b,load,1);
                            if (reg==RB_NO_INDEX) continue;
                            if (reg!=r) refs[r]=RB_NO_INDEX;
                            ins[2]=reg; load[0]=OP_COUNT;
                        }
                    } else if (site.argc && r==site.args) {
                        if (load[0]==OP_GET) {
                            if (load[2]) continue;
                            site.args=load[3]; refs[r]=RB_NO_INDEX; load[0]=OP_COUNT;
                        } else {
                            uint32_t reg=lift_scalar(&p,b,load,1);
                            if (reg==RB_NO_INDEX) continue;
                            if (reg!=r) refs[r]=RB_NO_INDEX;
                            site.args=reg; load[0]=OP_COUNT;
                        }
                    }
                }
                if (site.argc && !site.flags && !map[i/4] && refs[site.args]==2 &&
                    !(s->flags&RB_COMPILE_PRELUDE)) {
                    if (freeze_text(c,i,site.args)) site.flags=RB_ARGS_TEXT;
                    if (c->p->status!=RB_OK) { rb_mem(s,map,bytes,0); return c->p->status; }
                }
                memcpy(b->metadata+ins[3],&site,sizeof(site));
                /* A local argument needs a snapshot if its cell has closed.
                 * A direct local destination then needs a separate temporary. */
                if (i+4<n && !map[i/4+1] && w[i+4]==OP_SET && w[i+5]==a && !w[i+6] &&
                    refs[a]==2 && (!site.argc || site.args>=b->local_count || scratch)) {
                    ins[1]=w[i+7]; refs[a]=RB_NO_INDEX; w[i+4]=OP_COUNT;
                }
            } else if (site.argc>=2 && !(site.flags&(RB_ARGS_PACKED|RB_ARGS_KEYWORDS)) &&
                       (b->handler_count || (b->flags&(C_METHOD|C_PROC)))) {
                /* Lift single-use immediate constants feeding a multi-arg window
                 * into their own prologue slot so loops and simple frames skip them. */
                for (j=i;j>=8 && i-j<=32 && !map[j/4];j-=4) {
                    uint32_t *load=w+j-4,r=load[1];
                    if (load[0]==OP_CONST && r>=site.args && r<site.args+site.argc &&
                        r>=b->local_count && refs[r]==2 && lift_scalar(&p,b,load,0)!=RB_NO_INDEX)
                        load[0]=OP_COUNT;
                }
            }
        }
    }
    /* A terminal conditional arm can finish with its own value. Walk
     * backwards so nested arms can use an already simplified exit. Keep
     * the shared FINISH for other paths, including an implicit nil arm. */
    if (!b->handler_count) for (i=n-8;i;i-=4) {
        uint32_t next=i+4;
        if (w[i]!=OP_MOVE || w[i+1]<b->local_count) continue;
        if (w[next]==OP_JUMP && w[next+2]>next) next=w[next+2];
        if (w[next]!=OP_FINISH || w[next+1]!=w[i+1]) continue;
        w[i]=OP_FINISH; w[i+1]=w[i+2]; w[i+2]=0;
        if (next!=i+4 && !map[i/4+1]) w[i+4]=OP_COUNT;
    }
    /* Pack a single-use expression directly into a later argument slot.
     * Temps are issued in order. The reverse direction can assign a live
     * conditional result or overwrite the old value of an operator assignment.
     * Keep the producer at its original PC, including across intervening
     * calls, and never redirect a write across an incoming edge. At this
     * point counts are dead, so a tagged PC needs no extra scratch array. */
    {
        const uint32_t def=TEMP>>1; /* Builder PCs occupy at most 22 bits. */
        uint32_t start=4,self=RB_NO_INDEX,last_set=RB_NO_INDEX;
        for (i=4;i<n;i+=4) {
            uint32_t op=w[i],a=w[i+1],r=w[i+2];
            if (map[i/4]) { start=i; last_set=RB_NO_INDEX; }
            if (op==OP_COUNT) continue;
            /* A conditional's MOVE destination starts at nil in a fresh,
             * forward-only method or redo-free block. Keep explicit literals. */
            if (i>=prefix && fresh && op==OP_CONST && a>=b->local_count && (refs[a]&TEMP) && b->constants[r]==RB_NIL) {
                if (compact_ok) fresh_nil[a]=1;
                w[i]=OP_COUNT; continue;
            }
            if (op==OP_GET && last_set!=RB_NO_INDEX && w[last_set+2]==r && w[last_set+3]==w[i+3] &&
                a>=b->local_count && refs[a]==2) {
                uint32_t k=i+4;
                while (k<n && !map[k/4] && w[k]==OP_COUNT) k+=4;
                if (k<n && !map[k/4]) {
                    uint32_t src=w[last_set+1], next_op=w[k];
                    int ok=0;
                    if (next_op==OP_SEND && w[k+2]==a) {
                        rb_site site;
                        memcpy(&site,b->metadata+w[k+3],sizeof(site));
                        if (!(site.flags & RB_TEXT_CONSUME)) { w[k+2]=src; ok=1; }
                    } else if ((next_op==OP_BRANCH_FALSE || next_op==OP_BRANCH_TRUE || next_op==OP_FINISH) &&
                               w[k+1]==a) {
                        w[k+1]=src; ok=1;
                    }
                    if (ok) {
                        refs[a]=RB_NO_INDEX; refs[src]=3;
                        w[i]=OP_COUNT; last_set=RB_NO_INDEX;
                        continue;
                    }
                }
            }
            last_set=(op==OP_SET && a>=b->local_count) ? i : RB_NO_INDEX;
            if ((op==OP_MOVE || op==OP_SEND) && r>=b->local_count &&
                (refs[r]&(TEMP|def))==def && (refs[r]^def)>=start) {
                uint32_t pc=refs[r]^def;
                if (op==OP_MOVE && a>r) {
                    w[pc+1]=a;
                    refs[r]=RB_NO_INDEX; w[i]=OP_COUNT;
                    if (w[pc]==OP_CONST && refs[a]==(TEMP|1u) && lift_scalar(&p,b,w+pc,0)!=RB_NO_INDEX)
                        w[pc]=OP_COUNT;
                } else if (op==OP_SEND && w[pc]==OP_SELF && (b->flags&(C_METHOD|C_PROC)) &&
                           (self!=RB_NO_INDEX || p.count<sizeof(p.loads)/sizeof(*p.loads))) {
                    /* All receiver reads observe the same frame self, even
                     * across calls. Keep the load for slow entry and redo. */
                    if (self==RB_NO_INDEX) {
                        memcpy(p.loads[p.count++],w+pc,sizeof(*p.loads)); self=r;
                    } else { w[i+2]=self; refs[r]=RB_NO_INDEX; }
                    w[pc]=OP_COUNT;
                } else if (op==OP_SEND && w[pc]==OP_SEND && !(s->flags&RB_COMPILE_PRELUDE))
                    text_chain(b,w[pc+3],w[i+3]);
            }
            if ((op==OP_CONST || op==OP_GET || op==OP_SEND || op==OP_SELF ||
                 op==OP_IVAR_GET || op==OP_CELL_GET) && a>=b->local_count && refs[a]==2)
                refs[a]=def|i;
        }
    }
    /* Order prologue loads so untraced immediate constants precede OP_SELF
     * and any Symbol loads follow it, maximizing seed_count and seed_self. */
    if (p.count>1) {
        uint32_t ordered[32][4], out=0;
        for (i=0;i<p.count;++i)
            if (p.loads[i][0]==OP_CONST && !rb_is_symbol(b->constants[p.loads[i][2]]))
                memcpy(ordered[out++],p.loads[i],sizeof(*ordered));
        for (i=0;i<p.count;++i)
            if (p.loads[i][0]==OP_SELF)
                memcpy(ordered[out++],p.loads[i],sizeof(*ordered));
        for (i=0;i<p.count;++i)
            if (p.loads[i][0]==OP_CONST && rb_is_symbol(b->constants[p.loads[i][2]]))
                memcpy(ordered[out++],p.loads[i],sizeof(*ordered));
        memcpy(p.loads,ordered,out*sizeof(*ordered));
        p.count=out;
    }
    /* Reuse the two scratch arrays for the final PC and register maps.
     * Keep the leading nil at PC zero as the checked block redo entry. */
    if (compact_ok && slots>b->local_count+1) {
        uint32_t first[256], last[256], wend[256], busy[256];
        uint32_t max_reg=b->local_count+1;
        for (i=0;i<slots;++i) { first[i]=UINT32_MAX; last[i]=0; wend[i]=i+1; busy[i]=0; }
        for (i=0;i<=b->local_count;++i) { first[i]=0; last[i]=n; }
        for (i=0;i<p.count;++i) {
            uint32_t r=p.loads[i][1];
            first[r]=0; last[r]=n;
        }
        for (i=b->local_count+1;i<slots;++i) if (fresh_nil[i]) first[i]=0;
        for (i=4;i<n;i+=4) {
            uint32_t op=w[i];
            unsigned mask;
            if (op==OP_COUNT) continue;
            mask=register_mask(op,w[i+3]);
            for (j=0;j<3;++j) if (mask&(1u<<j)) {
                uint32_t r=w[i+1+j];
                if (i<first[r]) first[r]=i;
                if (i>last[r]) last[r]=i;
            }
            if ((op==OP_ARRAY || op==OP_TEXT_JOIN) && w[i+3]) {
                uint32_t start=w[i+2], end=start+w[i+3], k;
                for (k=start;k<end;++k) {
                    if (i<first[k]) first[k]=i;
                    if (i>last[k]) last[k]=i;
                }
                if (end>wend[start]) wend[start]=end;
            } else if (op==OP_SEND || op==OP_YIELD || op==OP_SUPER || op==OP_PRIMITIVE ||
                       op==OP_DEF_EXT || op==OP_CLASS_EXT) {
                rb_site site;
                uint32_t off=op==OP_SEND ? w[i+3] : w[i+2];
                memcpy(&site,b->metadata+off,sizeof(site));
                if (site.flags & RB_META_SINGLE_DEF) {
                    uint32_t r=site.args;
                    if (i<first[r]) first[r]=i;
                    if (i>last[r]) last[r]=i;
                } else if (site.flags & RB_META_CLASS) {
                    if (site.flags & (RB_CLASS_SUPER|RB_CLASS_SINGLETON)) {
                        uint32_t r=site.argc;
                        if (i<first[r]) first[r]=i;
                        if (i>last[r]) last[r]=i;
                    }
                } else if (site.argc) {
                    uint32_t start=site.args, end=start+site.argc, k;
                    for (k=start;k<end;++k) {
                        if (i<first[k]) first[k]=i;
                        if (i>last[k]) last[k]=i;
                    }
                    if (site.argc>=2 && start>=b->local_count && end>wend[start]) wend[start]=end;
                }
            }
        }
        for (i=0;i<=b->local_count;++i) { refs[i]=i; busy[i]=UINT32_MAX; }
        for (i=b->local_count+1;i<slots;) {
            uint32_t end=wend[i], k;
            for (k=i;k<end;++k) if (wend[k]>end) end=wend[k];
            uint32_t len=end-i;
            uint32_t gf=UINT32_MAX, gl=0;
            for (k=i;k<end;++k) {
                if (first[k]<gf) gf=first[k];
                if (last[k]>gl) gl=last[k];
            }
            if (gf==UINT32_MAX) {
                for (k=i;k<end;++k) refs[k]=b->local_count;
            } else {
                uint32_t slot, chosen=max_reg;
                for (slot=b->local_count+1;slot+len<=256;++slot) {
                    for (k=0;k<len;++k)
                        if (busy[slot+k] && (gf==0 || busy[slot+k]>=gf)) break;
                    if (k==len) { chosen=slot; break; }
                }
                for (k=0;k<len;++k) {
                    refs[i+k]=chosen+k;
                    busy[chosen+k]=gl==n ? UINT32_MAX : gl;
                }
                if (chosen+len>max_reg) max_reg=chosen+len;
            }
            i=end;
        }
        refs[slots]=max_reg;
        b->register_count=max_reg;
    } else {
        for (i=0;i<=slots;++i) {
            uint32_t live=refs[i]!=RB_NO_INDEX;
            refs[i]=used; used+=live;
        }
        b->register_count=refs[slots];
    }
    used=0;
    for (i=0;i<n;i+=4) {
        map[i/4]=used+(i>=prefix ? p.count*4 : 0);
        if (w[i]!=OP_COUNT) {
            memmove(w+used,w+i,4*sizeof(*w)); used+=4;
        }
    }
    memmove(w+prefix+p.count*4,w+prefix,(used-prefix)*sizeof(*w));
    memcpy(w+prefix,p.loads,p.count*sizeof(*p.loads)); used+=p.count*4;
    for (i=0;i<used;i+=4) {
        unsigned mask=register_mask(w[i],w[i+3]);
        if (pc_operand(w+i)) w[i+2]=map[w[i+2]/4];
        for (j=0;j<3;++j) if (mask&(1u<<j)) w[i+j+1]=refs[w[i+j+1]];
    }
    for (i=0;i<b->handler_count;++i) {
        rb_handler *h=b->handlers+i;
        h->start_pc=map[h->start_pc/4]; h->end_pc=map[h->end_pc/4];
        h->entry_pc=map[h->entry_pc/4]; h->resume_pc=map[h->resume_pc/4];
        h->value_slot=refs[h->value_slot];
    }
    for (i=0;i<b->metadata_bytes;i+=sizeof(rb_site)) {
        rb_site site; memcpy(&site,b->metadata+i,sizeof(site));
        if (site.flags & RB_META_LINE) {
            if (site.selector>=n) goto invalid;
            site.selector=map[site.selector/4];
        } else if (site.flags & RB_META_CLASS) {
            if (site.flags & (RB_CLASS_SUPER|RB_CLASS_SINGLETON)) site.argc=refs[site.argc];
        } else if (site.flags & RB_META_SINGLE_DEF) {
            site.args=refs[site.args];
        } else if (!(site.flags & RB_META_PARAMETER)) {
            site.args=site.argc ? refs[site.args] : b->local_count;
        }
        memcpy(b->metadata+i,&site,sizeof(site));
    }
    rb_mem(s,map,bytes,0);
    if (rb_code_capacity(n)!=rb_code_capacity(used)) {
        w=rb_mem(s,w,rb_code_capacity(n)*sizeof(*w),used*sizeof(*w));
        if (!w) return RB_OOM;
        b->words=w; b->flags&=~C_SPARE_WORDS;
    }
    b->word_count=used;
    return RB_OK;
invalid:
    rb_mem(s,map,bytes,0);
    return rb_fail(s,RB_CORE_RUNTIME_ERROR,"invalid compiler operand");
}
