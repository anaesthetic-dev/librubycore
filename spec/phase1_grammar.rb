# Optional differential replay of the very same source strings as core-test.
abort 'MRI 3.4.1 required' unless RUBY_ENGINE == 'ruby' && RUBY_VERSION == '3.4.1'
require 'rbconfig'
file = File.expand_path('../tests/grammar_cases.inc', __dir__)
programs = File.readlines(file, chomp: true).map.with_index(1) do |line, n|
  literal = line[/\AGRAMMAR\((".*")\)\z/, 1] or abort "Unrecognized grammar fixture at #{file}:#{n}"
  literal.undump
end
abort 'No grammar fixtures' if programs.empty?
parser = ENV.fetch('PHASE1_PARSER', 'prism')
programs.each_with_index do |source, i|
  # A fresh top-level namespace per case matches the freshly booted C state.
  ok = system(RbConfig.ruby, "--parser=#{parser}", '--disable-gems', '-e',
              'exit(eval(ARGV.fetch(0), TOPLEVEL_BINDING) == 42 ? 0 : 1)', source)
  abort "Phase 1 case #{i + 1}: #{source}" unless ok
end
puts "#{programs.size} Phase 1 grammar cases matched 42"
