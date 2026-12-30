/* Standard profile value gems test (numeric, string, array + JIT fast leaves). */
#include <ruby_gem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#define OK(expr) CHECK((expr) == RB_OK)

static void expect_int(rb_handle_scope *sc, const char *src, int64_t expected) {
    rb_handle h;
    int64_t n = 0;
    rb_status st = rb_eval(sc, src, strlen(src), NULL, &h);
    if (st != RB_OK) {
        char buf[512]; size_t len = 0;
        if (rb_copy_string(sc, h, buf, sizeof(buf) - 1, &len) == RB_OK) {
            buf[len] = '\0';
            fprintf(stderr, "eval failed for [%s]: %s\n", src, buf);
        } else {
            fprintf(stderr, "eval failed for [%s] (status=%d)\n", src, (int)st);
        }
        exit(1);
    }
    OK(rb_get_integer(sc, h, &n));
    if (n != expected) {
        fprintf(stderr, "mismatch for [%s]: got %lld expected %lld\n",
                src, (long long)n, (long long)expected);
        exit(1);
    }
}

static void *test_alloc(void *ctx, void *ptr, size_t before, size_t after) {
    if (!after) { free(ptr); return NULL; }
    if (*(int *)ctx && after > before) return NULL;
    return realloc(ptr, after);
}

static rb_status propagate(const rb_status *statuses, size_t *index) {
    RB_TRY(statuses[(*index)++]);
    return RB_OK;
}

static void test_bulk(void) {
    int deny = 0;
    rb_config cfg = {test_alloc, &deny, 32u * 1024u * 1024u};
    rb_state *s;
    rb_handle_scope sc;
    rb_handle a, value, item, bytes;
    int64_t n;
    size_t length, index = 0;
    const rb_status statuses[] = {RB_OK, RB_EXCEPTION, RB_TRANSFER, RB_OOM, RB_LIMIT, RB_BUSY, RB_BAD_HANDLE};
    for (size_t i = 0; i < sizeof(statuses)/sizeof(*statuses); ++i) {
        CHECK(propagate(statuses, &index) == statuses[i]);
        CHECK(index == i + 1);
    }
    OK(rb_open(&cfg, &s));
    OK(rb_scope_open(s, &sc));
    OK(rb_make_integer(&sc, 42, &value));
    OK(rb_make_array(&sc, 1, &value, &a));
    CHECK(rb_array_append_span(&sc, a, a, 0, 1, SIZE_MAX) == RB_LIMIT);
    CHECK(rb_array_fill_span(&sc, a, SIZE_MAX, 2, value) == RB_LIMIT);
    deny = 1;
    CHECK(rb_array_fill_span(&sc, a, 0, 4096, value) == RB_OOM);
    CHECK(rb_array_append_span(&sc, a, a, 0, 1, 4096) == RB_OOM);
    deny = 0;
    OK(rb_array_length(&sc, a, &length));
    CHECK(length == 1);
    OK(rb_array_get(&sc, a, 0, &item));
    OK(rb_get_integer(&sc, item, &n));
    CHECK(n == 42);
    OK(rb_make_string(&sc, "A\0\xff", 3, &bytes));
    OK(rb_string_bytes_array(&sc, bytes, &bytes));
    rb_collect(s);
    OK(rb_array_get(&sc, bytes, 1, &item));
    OK(rb_get_integer(&sc, item, &n));
    CHECK(n == 0);
    OK(rb_array_get(&sc, bytes, 2, &item));
    OK(rb_get_integer(&sc, item, &n));
    CHECK(n == 255);
    rb_collect(s);
    {
        rb_handle_scope inner;
        rb_handle young;
        OK(rb_scope_open(s, &inner));
        OK(rb_make_string(&inner, "test", 4, &young));
        OK(rb_array_fill_span(&inner, a, 1, 8, young));
        OK(rb_scope_close(&inner));
    }
    rb_collect(s);
    OK(rb_array_get(&sc, a, 8, &item));
    OK(rb_string_bytes_array(&sc, item, &bytes));
    OK(rb_array_length(&sc, bytes, &length));
    CHECK(length == 4);
    {
        rb_handle callback, result;
        const char *source="class ParentCb; def f; 21; end; end; class ChildCb < ParentCb; "
                           "def f; super * 2; end; end; ChildCb.new.method(:f)";
        OK(rb_eval(&sc,source,strlen(source),NULL,&callback));
        rb_collect(s);
        OK(rb_call(&sc,callback,"call",0,NULL,&result));
        OK(rb_get_integer(&sc,result,&n));
        CHECK(n==42);
    }
    OK(rb_scope_close(&sc));
    rb_close(s);
}

static void run_suite(rb_handle_scope *sc) {
    expect_int(sc, "a = [1,2,3,4]; a.concat(a); a == [1,2,3,4,1,2,3,4] ? 1 : 0", 1);
    expect_int(sc, "a = []; a.fill([], 2, 3); a.concat(['abc']); a[2] << 7; a[0] == nil && a[4][0] == 7 && a[5] == 'abc' ? 1 : 0", 1);
    expect_int(sc, "a = [1].freeze; begin; a.fill(2); 0; rescue FrozenError; a[0]; end", 1);
    expect_int(sc, "begin; [1].fill { |i| raise 'stop' }; 0; rescue RuntimeError; 1; end", 1);
    expect_int(sc, "[1,2].fill { |i| break 42 }", 42);
    expect_int(sc, "a = [[1]] * 5; a[0] << 4; a[4][1]", 4);
    expect_int(sc, "a = [1,2]; a.fill { |i| a.clear; 7 }; a.length", 0);
    expect_int(sc, "a = []; a.fill(1, 3) { |i| a.length }; a[1]", 4);
    expect_int(sc, "a = []; a << a; begin; a.join; 0; rescue ArgumentError; 1; end", 1);
    expect_int(sc, "a = []; b = [a]; a << b; begin; a.flatten; 0; rescue ArgumentError; 1; end", 1);
    expect_int(sc, "a = [1]; [a,a].flatten == [1,1] && [a,a].join == '11' ? 1 : 0", 1);
    expect_int(sc, "m = [42].method(:[]); 50.times { m[0] }; m.call(0)", 42);
    expect_int(sc, "class BoundTest; def score(x); x+1; end; end; o=BoundTest.new; m=o.method(:score); "
                   "class BoundTest; def score(x); x+8; end; end; m[1]*10 + o.score(1)", 29);
    expect_int(sc, "class FieldsTest; attr_accessor :x; end; t=FieldsTest.new; t.x=7; t.x", 7);
    expect_int(sc, "class Reading; attr_reader 'a'; alias_method(:old_a,:a); "
                   "def initialize(v); @a=v; end; end; "
                   "x=Reading.new(4); y=Reading.new(5); saved=x.method(:a); "
                   "n=0; t=0; while n<200; t+=x.a+y.a; n+=1; end; "
                   "class Reading; def a; 10; end; end; t+saved.call+x.a+y.old_a", 1819);
    expect_int(sc, "class EmptyReader; attr_reader :absent; end; o=EmptyReader.new; "
                   "begin; o.absent(1); 0; rescue ArgumentError; o.absent.nil? ? 1 : 0; end", 1);
    expect_int(sc, "module NamedField; attr_accessor :num; end; class NamedRecord; "
                   "include NamedField; end; rec=NamedRecord.new; rec.num=42; rec.num", 42);
    expect_int(sc, "module FunctionsTest; module_function; def four; 4; end; end; FunctionsTest.four", 4);
    expect_int(sc, "class CallbackTest; def compute(a: 2); yield a; end; end; "
                   "obj=CallbackTest.new; m=obj.method(:compute); "
                   "m.receiver.equal?(obj) && m.name==:compute && m.owner==CallbackTest ? m.call(a: 5){|v| v+2} : 0", 7);
    expect_int(sc, "a=[1,2,3]; a[1,1]=a; a==[1,1,2,3,3] ? 1 : 0", 1);
    expect_int(sc, "a=[1,2,3]; a.rotate!(-1); a[0]*10+a[1]", 31);
    expect_int(sc, "a,b=1,2; a,b=b,a; a*10+b", 21);
    expect_int(sc, "a,*b,c=[1,2,3,4]; a+b.length+c", 7);
    expect_int(sc, "a=[1,2,3,4]; a[0,2],a[2,2]=a[2,2],a[0,2]; a[0]*10+a[3]", 32);
    expect_int(sc, "a = [*1..3]; a.rotate!(1); a[0]+a[2]", 3);
    expect_int(sc, "a = [[1,2],[3,4]].transpose; a[0][1]", 3);
    expect_int(sc, "(!false && ~0 == -1 && %w(a b)[1] == 'b') ? 1 : 0", 1);
    expect_int(sc, "('-ab' =~ /\\A-(\\w{2,})\\z/) == 0 && ('--ab' =~ /\\A-(\\w{2,})\\z/) == nil ? 1 : 0", 1);
    /* 1. Optcarrot value runtime probes (5/5) */
    expect_int(sc, "0x100[8]", 1);
    expect_int(sc, "\"NES\".bytes[1]", 69);
    expect_int(sc, "[0, 0].fill(255)[1]", 255);
    expect_int(sc, "([0xff] * 8).length", 8);
    expect_int(sc, "a = [1, 2, 3]; r = a.slice!(1, 2); r[1] * 10 + a.length", 31);

    expect_int(sc, "[1,2,3].slice(-2...3) == [2,3] && 'abc'.byteslice(3..4) == '' ? 1 : 0", 1);
    expect_int(sc, "[1].slice(2..4).nil? && 'abc'.byteslice(-5..0).nil? ? 1 : 0", 1);
    expect_int(sc, "begin; [1].slice('a'..'b'); 0; rescue TypeError; 1; end", 1);
    expect_int(sc, "begin; 'x'.byteslice('a'..'b'); 0; rescue TypeError; 1; end", 1);

    /* 2. Numeric & Object */
    expect_int(sc, "0b10110[1, 3]", 3);
    expect_int(sc, "0b10110[1..3]", 3);
    expect_int(sc, "0b10110[1...4]", 3);
    expect_int(sc, "(-1)[100]", 1);
    expect_int(sc, "i=0; t=0; ix=[-1,0,1,62,63,200]; while i<600; "
                   "k=ix[i%6]; t+=(-2)[k]*10+3[k]; i+=1; end; t", 4200);
    expect_int(sc, "def bit_at(n,k); n[k]; end; 100.times { bit_at(42,1) }; "
                   "bit_at(42,1..4)+bit_at(42,0)", 5);
    expect_int(sc, "0.bit_length + 1.bit_length + 255.bit_length + (-1).bit_length + (-2).bit_length", 10);
    expect_int(sc, "(-42).abs", 42);
    expect_int(sc, "4.even? && 5.odd? && 0.zero? && 1.positive? && (-1).negative? ? 1 : 0", 1);
    expect_int(sc, "0.nonzero?.nil? && 7.nonzero? == 7 ? 1 : 0", 1);
    expect_int(sc, "43.pred", 42);
    expect_int(sc, "0.send(:~)", -1);
    expect_int(sc, "65.chr == 'A' && 0x2603.chr.bytesize == 3 ? 1 : 0", 1);
    expect_int(sc, "48.gcd(18) * 100 + 12.lcm(18)", 636);
    expect_int(sc, "255.to_s(16) == 'ff' && (-42).to_s(2) == '-101010' ? 1 : 0", 1);
    expect_int(sc, "1234.digits == [4, 3, 2, 1] ? 1 : 0", 1);
    expect_int(sc, "s = 0; 1.upto(5) { |i| s = s + i }; 5.downto(3) { |i| s = s + i }; 0.step(10, 2) { |i| s = s + i }; s", 57);
    expect_int(sc, "1.upto(100) { |i| break i * 2 if i == 21 }", 42);
    expect_int(sc, "3.7.floor * 100 + 3.2.ceil * 10 + 3.5.round + (-3.7).truncate", 341);
    expect_int(sc, "(3.14159.round(2) * 100).to_i", 314);
    expect_int(sc, "Integer('0x2a') + Integer('1_000') - 1000", 42);
    expect_int(sc, "Float('42.5').to_i", 42);
    expect_int(sc, "String(42) == '42' && Array(42) == [42] && Array(nil) == [] ? 1 : 0", 1);
    expect_int(sc, "42.is_a?(Integer) && 42.kind_of?(Object) && 42.instance_of?(Integer) && nil.nil? ? 1 : 0", 1);
    expect_int(sc, "x = 0; 42.tap { |v| x = v }.itself + x", 84);

    /* 3. String */
    expect_int(sc, "s = String.new('abc'); s.getbyte(0) + s.getbyte(-1)", 196);
    expect_int(sc, "s = 'abc'; s.setbyte(1, 66); s == 'aBc' ? 1 : 0", 1);
    expect_int(sc, "'A'.ord + 0x2603.chr.ord", 65 + 0x2603);
    expect_int(sc, "('hi' + 0x2603.chr).length", 3);
    expect_int(sc, "'hello'.ascii_only? && (0x2603.chr.ascii_only? == false) ? 1 : 0", 1);
    expect_int(sc, "'abcdef'.byteslice(2, 3) == 'cde' && 'abcdef'[1..3] == 'bcd' && 'abcdef'[-2] == 'e' ? 1 : 0", 1);
    expect_int(sc, "'hello world'.include?('wor') && 'hello'.start_with?('x', 'he') && 'hello'.end_with?('lo') ? 1 : 0", 1);
    expect_int(sc, "'ababa'.index('ba') * 10 + 'ababa'.rindex('ba')", 13);
    expect_int(sc, "'AbC'.casecmp?('abc') && 'AbC'.casecmp('abd') == -1 ? 1 : 0", 1);
    expect_int(sc, "('ab' * 3) == 'ababab' ? 1 : 0", 1);
    expect_int(sc, "s = 'a'; s << 'b' << 99; s.concat('d', 'e'); s == 'abcde' ? 1 : 0", 1);
    expect_int(sc, "'aBc'.upcase == 'ABC' && 'aBc'.downcase == 'abc' && 'aBC'.capitalize == 'Abc' && 'aBc'.swapcase == 'AbC' ? 1 : 0", 1);
    expect_int(sc, "'abcd'.reverse == 'dcba' ? 1 : 0", 1);
    expect_int(sc, "\"  hi \\t\\n\".strip == 'hi' && '  hi'.lstrip == 'hi' && 'hi  '.rstrip == 'hi' ? 1 : 0", 1);
    expect_int(sc, "\"hi\\r\\n\".chomp == 'hi' && 'hi!'.chomp('!') == 'hi' && 'hi!'.chop == 'hi' ? 1 : 0", 1);
    expect_int(sc, "' -42abc'.to_i + '0x2a'.hex + '52'.oct", 42);
    expect_int(sc, "'3.5'.to_f == 3.5 && 'foo'.to_sym == :foo ? 1 : 0", 1);
    expect_int(sc, "'pre_val_suf'.delete_prefix('pre_').delete_suffix('_suf') == 'val' ? 1 : 0", 1);
    expect_int(sc, "'x'.ljust(3, '.') == 'x..' && 'x'.rjust(3, '.') == '..x' && 'x'.center(3, '.') == '.x.' ? 1 : 0", 1);
    expect_int(sc, "'hello'.tr('a-z', 'A-Z') == 'HELLO' && 'hello'.tr('el', '') == 'ho' ? 1 : 0", 1);
    expect_int(sc, "'a,b,c,'.split(',') == ['a', 'b', 'c'] && 'a,b,c,'.split(',', -1).length == 4 ? 1 : 0", 1);
    expect_int(sc, "'  one  two   three '.split == ['one', 'two', 'three'] ? 1 : 0", 1);
    expect_int(sc, "'foo bar foo'.sub('foo', 'X') == 'X bar foo' && 'foo bar foo'.gsub('foo') { |m| m.upcase } == 'FOO bar FOO' ? 1 : 0", 1);
    expect_int(sc, "s = 'hi'.freeze; begin; s << '!'; 0; rescue FrozenError; 1; end", 1);
    expect_int(sc, "raw = [0x12, 0x3456, 0x01020304, 'NES'].pack('CnNa4'); "
                   "u = raw.unpack('CnNa4'); u[0] == 0x12 && u[1] == 0x3456 && u[2] == 0x01020304 && u[3] == \"NES\\0\" ? 1 : 0", 1);
    expect_int(sc, "\"\\xAB\\xCD\".unpack1('H*') == 'abcd' ? 1 : 0", 1);

    /* 4. Array */
    expect_int(sc, "Array.new(4, 7).sum", 28);
    expect_int(sc, "Array.new(5) { |i| i * i } == [0, 1, 4, 9, 16] ? 1 : 0", 1);
    expect_int(sc, "a = [1, 2, 3, 4]; a.fill(9, 1, 2); a == [1, 9, 9, 4] ? 1 : 0", 1);
    expect_int(sc, "a = [0, 0, 0]; a.fill { |i| i + 10 }; a == [10, 11, 12] ? 1 : 0", 1);
    expect_int(sc, "([1, 2] * '-') == '1-2' && [1, 2, 3].join(':') == '1:2:3' ? 1 : 0", 1);
    expect_int(sc, "[10, 20, 30, 40].slice(1..2) == [20, 30] && [10, 20, 30].first(2) == [10, 20] && [10, 20, 30].last == 30 ? 1 : 0", 1);
    expect_int(sc, "a = [2, 3]; a.unshift(0, 1); x = a.shift; y = a.shift(2); x == 0 && y == [1, 2] && a == [3] ? 1 : 0", 1);
    expect_int(sc, "([1, 2] + [3, 4]).reverse == [4, 3, 2, 1] ? 1 : 0", 1);
    expect_int(sc, "[1, nil, 2, nil, 3].compact == [1, 2, 3] ? 1 : 0", 1);
    expect_int(sc, "[1, [2, [3, 4]]].flatten == [1, 2, 3, 4] && [1, [2, [3]]].flatten(1) == [1, 2, [3]] ? 1 : 0", 1);
    expect_int(sc, "[1, 2, 1, 3, 2].uniq == [1, 2, 3] ? 1 : 0", 1);
    expect_int(sc, "[5, 2, 8, 1, 9, 3].sort == [1, 2, 3, 5, 8, 9] ? 1 : 0", 1);
    expect_int(sc, "[1, 3, 2].sort { |a, b| b <=> a } == [3, 2, 1] ? 1 : 0", 1);
    expect_int(sc, "[1, 2, 3, 4].select { |x| x.even? } == [2, 4] && [1, 2, 3, 4].reject { |x| x.even? } == [1, 3] ? 1 : 0", 1);
    expect_int(sc, "[1, 2, 3].include?(2) && [10, 20, 30, 20].rindex(20) == 3 && [1, 2, 3].count { |x| x > 1 } == 2 ? 1 : 0", 1);
    expect_int(sc, "[2, 4, 6].all? { |x| x.even? } && [1, 3, 5].none? { |x| x.even? } && [1, 2, 3].one? { |x| x == 2 } ? 1 : 0", 1);
    expect_int(sc, "s = 0; [10, 20, 30].each_with_index { |v, i| s = s + v * i }; s", 80);

    /* 5. Hot loops exercising JIT-visible fast leaves */
    expect_int(sc, "s = 'ABCDEFGH'; i = 0; t = 0; while i < 300; t = t + s.getbyte(i % 8) + i[0]; i = i + 1; end; t", 20692);
}

int main(void) {
    rb_state *s;
    rb_handle_scope sc;

    test_bulk();
    OK(rb_open(NULL, &s));
    OK(rb_scope_open(s, &sc));
    run_suite(&sc);
    OK(rb_scope_close(&sc));
    rb_close(s);

#if RB_ENABLE_JIT
    OK(rb_open(NULL, &s));
    if (rb_set_jit_limit(s, 262144) == RB_OK) {
        OK(rb_scope_open(s, &sc));
        run_suite(&sc);
        OK(rb_scope_close(&sc));
    }
    rb_close(s);
#endif
    return 0;
}
