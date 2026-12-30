/* Standard profile IO, File, FileTest, Dir, Kernel sprintf, and demand-loaded StringIO tests. */
#include <ruby_core.h>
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

int main(void) {
    rb_state *s;
    rb_handle_scope sc;

    OK(rb_open(NULL, &s));
    OK(rb_scope_open(s, &sc));

    /* 1. Startup $LOADED_FEATURES stays empty; STDIN/STDOUT/STDERR wired. */
    expect_int(&sc, "$LOADED_FEATURES.length", 0);
    expect_int(&sc, "$stdin.fileno == 0 && $stdout.fileno == 1 && $stderr.fileno == 2 ? 1 : 0", 1);
    expect_int(&sc, "STDOUT.closed? == false && STDIN.is_a?(IO) ? 1 : 0", 1);

    /* 2. Optcarrot File path probes + pure-C path helpers */
    expect_int(&sc, "File.basename('dir/probe.nes').bytesize", 9);
    expect_int(&sc, "File.extname('probe.nes').bytesize", 4);
    expect_int(&sc, "File.basename('/a/b/foo.rb', '.rb') == 'foo' && File.basename('/a/b/foo.rb', '.*') == 'foo' ? 1 : 0", 1);
    expect_int(&sc, "File.dirname('/a/b/c.txt') == '/a/b' && File.dirname('plain') == '.' ? 1 : 0", 1);
    expect_int(&sc, "File.extname('.bashrc') == '' && File.extname('a.tar.gz') == '.gz' ? 1 : 0", 1);
    expect_int(&sc, "File.join('a', 'b/', '/c', ['d', 'e']) == 'a/b/c/d/e' ? 1 : 0", 1);
    expect_int(&sc, "File.split('/a/b/c.rb') == ['/a/b', 'c.rb'] ? 1 : 0", 1);
    expect_int(&sc, "File.expand_path('../x/./y', '/a/b/c') == '/a/b/x/y' ? 1 : 0", 1);

    /* 3. Kernel sprintf / format */
    expect_int(&sc, "sprintf('%s=%04x (%d, %.2f, %b, %%)', 'v', 42, -7, 3.5, 5) == 'v=002a (-7, 3.50, 101, %)' ? 1 : 0", 1);

    /* 4. Temp directory, File.binwrite / File.binread (with NULs), File.open block auto-close,
     *    seek/pos/gets/readlines, File.stat, FileTest, rename, truncate, Dir.children, Errno::ENOENT. */
    {
        const char *tmp = getenv("TMPDIR");
        if (!tmp || !*tmp) tmp = getenv("TEMP");
        if (!tmp || !*tmp) tmp = getenv("TMP");
        if (!tmp || !*tmp) tmp = ".";
        rb_handle tmp_h;
        OK(rb_make_string(&sc, tmp, strlen(tmp), &tmp_h));
        OK(rb_define_global(&sc, "$test_tmp", tmp_h));
    }
    expect_int(&sc,
        "base = File.join($test_tmp, 'rb_phase53_test_dir'); "
        "if Dir.exist?(base); "
        "  Dir.children(base).each { |c| File.delete(File.join(base, c)) }; "
        "  Dir.rmdir(base); "
        "end; "
        "Dir.mkdir(base); "
        "p1 = File.join(base, 'probe.nes'); "
        "payload = \"NES\\x1a\\x00\\x01\\x02\" + ('A' * 24576); "
        "w = File.binwrite(p1, payload); "
        "got = File.binread(p1); "
        "ok1 = (w == payload.bytesize && got == payload && File.size(p1) == payload.bytesize && File.file?(p1)); "
        "st = File.stat(p1); "
        "ok2 = (st.size == payload.bytesize && st.file? && st.directory? == false && st.zero? == false); "
        "p2 = File.join(base, 'lines.txt'); "
        "leaked = nil; "
        "res = File.open(p2, 'wb') { |f| leaked = f; f.puts('alpha', 'beta'); f.write('gamma'); break 42 }; "
        "ok3 = (res == 42 && leaked.closed?); "
        "lines = File.readlines(p2); "
        "ok4 = (lines == [\"alpha\\n\", \"beta\\n\", \"gamma\"]); "
        "r_val = File.open(p2, 'rb') { |f| a = f.gets; f.rewind; b = f.read(5); [a, b, f.pos, f.eof?] }; "
        "ok5 = (r_val[0] == \"alpha\\n\" && r_val[1] == 'alpha' && r_val[2] == 5 && r_val[3] == false); "
        "File.truncate(p2, 5); "
        "ok6 = (File.read(p2) == 'alpha'); "
        "p3 = File.join(base, 'moved.txt'); "
        "File.rename(p2, p3); "
        "ok7 = (File.exist?(p2) == false && File.exist?(p3) && Dir.children(base).sort == ['moved.txt', 'probe.nes']); "
        "err = begin; File.read(File.join(base, 'nope')); 0; rescue Errno::ENOENT; 1; end; "
        "File.delete(p1, p3); Dir.rmdir(base); "
        "(ok1 && ok2 && ok3 && ok4 && ok5 && ok6 && ok7 && err == 1 && Dir.exist?(base) == false) ? 42 : 0",
        42);

    /* 5. IO.pipe + IO.select */
    expect_int(&sc,
        "res = IO.pipe { |r, w| "
        "  w.write('hello pipe'); w.close; "
        "  sel = IO.select([r], nil, nil, 1); "
        "  s = r.read; "
        "  (sel != nil && sel[0].length == 1 && s == 'hello pipe') ? 42 : 0 "
        "}; res",
        42);

    expect_int(&sc, "IO.pipe { |r,w| w.write('aa::bb::cc'); w.close; "
                    "r.gets('::') == 'aa::' && r.gets('::') == 'bb::' && r.read == 'cc' ? 1 : 0 }", 1);

    /* 6. Demand-loaded C gem: require 'stringio' */
    expect_int(&sc, "begin; StringIO; 0; rescue NameError; 1; end", 1);
    expect_int(&sc, "require('stringio') ? 1 : 0", 1);
    expect_int(&sc, "require('stringio') ? 1 : 0", 0);
    expect_int(&sc, "$LOADED_FEATURES == ['stringio'] ? 1 : 0", 1);
    expect_int(&sc,
        "sio = StringIO.new('hello'); "
        "a = sio.read(2); sio.pos = 5; sio << ' world'; sio.rewind; "
        "b = sio.read; sio.truncate(5); "
        "(a == 'he' && b == 'hello world' && sio.string == 'hello' && sio.size == 5) ? 42 : 0",
        42);

    expect_int(&sc, "s = 'abc'; f = StringIO.new(s); f.pos = 1; n = f.write(s); "
                    "n == 3 && s == 'aabc' ? 1 : 0", 1);
    expect_int(&sc, "s = 'ab' * 64; f = StringIO.new(s); f.pos = 128; f.write(s); "
                    "s == 'ab' * 128 ? 1 : 0", 1);
    OK(rb_scope_close(&sc));
    rb_close(s);
    return 0;
}
