# MRI reference for the same setup/body split used by ruby-steady.
path, marker, checksum, iterations = ARGV
abort 'usage: ruby --disable-yjit steady-reference.rb source.rb body-line-prefix checksum iterations' unless ARGV.size == 4
abort 'YJIT must be disabled' if defined?(RubyVM::YJIT) && RubyVM::YJIT.enabled?
abort 'RJIT must be disabled' if defined?(RubyVM::RJIT) && RubyVM::RJIT.enabled?
expected = Integer(checksum, 10)
count = Integer(iterations, 10)
abort 'invalid marker or iteration count' if marker.empty? || count <= 0
lines = File.binread(path).lines
matches = lines.each_index.select { |i| lines[i].start_with?(marker) }
abort 'expected a unique body marker' unless matches.size == 1
split = matches.first
source = lines.take(split).join + "\nproc do\n" + lines.drop(split).join + "\nend\n"
clock = Process::CLOCK_MONOTONIC
started = Process.clock_gettime(clock)
code = RubyVM::InstructionSequence.compile(source, path, path, 1)
compile_ms = (Process.clock_gettime(clock) - started) * 1000
started = Process.clock_gettime(clock)
body = code.eval
setup_ms = (Process.clock_gettime(clock) - started) * 1000
2.times { abort 'warmup checksum mismatch' unless body.call == expected }
started = Process.clock_gettime(clock)
count.times { abort 'checksum mismatch' unless body.call == expected }
wall_ms = (Process.clock_gettime(clock) - started) * 1000
printf("checksum=%d iterations=%d warmups=2 compile_ms=%.6f setup_ms=%.6f wall_ms=%.6f\n",
       expected, count, compile_ms, setup_ms, wall_ms)
