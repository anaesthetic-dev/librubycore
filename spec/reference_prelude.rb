# Optional manual Ruby 3.4.1 observations; ordinary tests consume the same
# project-authored expressions directly from C, without a Ruby executable.
raise 'Ruby 3.4.1 required' unless RUBY_VERSION == '3.4.1'
require 'rbconfig'
parser = RubyVM::InstructionSequence.compile('nil').to_a.fetch(4).fetch(:parser)
cases = File.readlines(File.join(__dir__, '../tests/prelude_cases.inc')).map do |line|
  line.match(/\APF\("(.*)"\)\s*\z/)[1]
end
cases.each_with_index do |source, index|
  script = "result = begin\n#{source}\nend\nexit(result.equal?(true) ? 0 : 1)"
  abort "failed group #{index + 1}" unless system(RbConfig.ruby, "--parser=#{parser}", '--disable-gems', '-e', script)
end
puts "#{RUBY_DESCRIPTION}: #{cases.length} prelude groups passed"
