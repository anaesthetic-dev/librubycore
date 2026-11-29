# Optional manual evidence. Routine C builds/tests do not invoke this script.
raise 'Ruby 3.4.1 required' unless RUBY_VERSION == '3.4.1'
require 'rbconfig'
source = File.read(File.join(__dir__, '../tests/arguments_test.c'))
table = source.split('static void ar_keyword_semantics(void) {', 2).last.split('    unsigned i;', 2).first
# These fixtures are deliberately one C string literal per line. Keep the
# reference and C oracle identical; isolate monkey patches in fresh processes.
cases = table.scan(/^        "((?:[^"\\]|\\.)*)"/).flatten.map do |text|
  raise 'unsupported C escape in fixture' if text.match?(/\\[^"\\]/)
  text.gsub(/\\(["\\])/, '\1')
end
raise 'missing keyword fixtures' if cases.empty?
parser = RubyVM::InstructionSequence.compile('nil').to_a.fetch(4).fetch(:parser)
if ARGV.empty?
  puts RUBY_DESCRIPTION
  cases.each_index do |i|
    raise "keyword observation #{i + 1} failed" unless system(RbConfig.ruby, "--parser=#{parser}", '--disable-gems', __FILE__, i.to_s)
  end
  puts "#{cases.length} keyword observation groups: passed"
else
  i = Integer(ARGV.fetch(0))
  fixture = cases.fetch(i)
  result = eval(fixture, TOPLEVEL_BINDING)
  if parser == :'parse.y' && fixture.include?("pass(a:42).eval('sink(...)')")
    # The shared C/Prism fixture expects SyntaxError. parse.y forwards a:42.
    raise 'unexpected Binding forwarding result' unless result == false && pass(a:42).eval('sink(...)') == 42
  else
    raise "false observation #{i + 1}: #{fixture}" unless result == true
  end
  puts "keyword group #{i + 1}: passed"
end
