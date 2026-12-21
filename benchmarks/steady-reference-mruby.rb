# mruby reference for the same setup/body split used by ruby-steady.
def fail_run(message)
  STDERR.puts("steady-reference-mruby: #{message}")
  exit(1)
end

def parse_int(text, label)
  idx = 0
  fail_run("invalid #{label}") if text.size == 0
  if text[0] == '-'
    idx = 1
    fail_run("invalid #{label}") if text.size == 1
  end
  while idx < text.size
    byte = text.getbyte(idx)
    fail_run("invalid #{label}") if byte < 48 || byte > 57
    idx += 1
  end
  text.to_i
end

# Isolate eval in a dedicated scope with prefixed names so mruby's eval
# cannot alias driver loop variables with benchmark locals.
def compile_mruby_body(__mruby_source, __mruby_path)
  eval(__mruby_source, nil, __mruby_path, 1)
end

def main
  if ARGV.size != 4
    STDERR.puts("usage: mruby steady-reference-mruby.rb source.rb body-line-prefix checksum iterations")
    exit(2)
  end

  path, marker, checksum_arg, iterations_arg = ARGV
  expected = parse_int(checksum_arg, "checksum")
  count = parse_int(iterations_arg, "iterations")
  fail_run("invalid marker or iteration count") if marker.empty? || count <= 0

  raw = File.read(path)
  lines = raw.split("\n", -1)
  lines.pop if lines.size > 0 && lines[-1] == ""

  matches = []
  idx = 0
  while idx < lines.size
    matches.push(idx) if lines[idx].start_with?(marker)
    idx += 1
  end
  fail_run("expected a unique body marker, found #{matches.size}") if matches.size != 1

  split = matches[0]
  head = lines[0, split].join("\n")
  tail = lines[split, lines.size - split].join("\n")
  source = head + "\nproc do\n" + tail + "\nend\n"

  # mruby compiles and evaluates together inside eval; report 0 for separate compile_ms.
  started = Time.now
  body = compile_mruby_body(source, path)
  setup_ms = (Time.now - started) * 1000.0
  fail_run("setup did not return a Proc") unless body.is_a?(Proc)

  warmups = 0
  while warmups < 2
    got = body.call
    fail_run("warmup checksum mismatch: expected #{expected}, got #{got}") unless got == expected
    warmups += 1
  end

  completed = 0
  started = Time.now
  while completed < count
    got = body.call
    fail_run("checksum mismatch: expected #{expected}, got #{got}") unless got == expected
    completed += 1
  end
  wall_ms = (Time.now - started) * 1000.0
  fail_run("iteration count mismatch") unless completed == count

  printf("checksum=%d iterations=%d warmups=2 compile_ms=%.6f setup_ms=%.6f wall_ms=%.6f\n",
         expected, count, 0.0, setup_ms, wall_ms)
end

main
