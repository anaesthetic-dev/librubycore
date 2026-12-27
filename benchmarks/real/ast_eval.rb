# Recursive AST evaluator with lexical environments, closures, super and rescue.
class EvalError < StandardError
end

class EnvFrame
  def initialize(parent = nil)
    @parent = parent
    @values = {}
  end

  def bind(name, value)
    @values[name] = value
    value
  end

  def lookup(name)
    if @values.key?(name)
      @values[name]
    else
      if @parent != nil
        @parent.lookup(name)
      else
        raise(EvalError, 'unbound:' + name)
      end
    end
  end
end

class ClosureVal
  def initialize(param, body, env)
    @param = param
    @body = body
    @env = env
  end

  def apply(arg)
    frame = EnvFrame.new(@env)
    frame.bind(@param, arg)
    @body.eval(frame)
  end
end

class AstNode
  def initialize(tag)
    @tag = tag
  end

  def tag
    @tag
  end

  def eval(env)
    nil
  end
end

class LitNode < AstNode
  def initialize(value)
    super(:lit)
    @value = value
  end

  def eval(env)
    @value
  end
end

class VarNode < AstNode
  def initialize(name)
    super(:var)
    @name = name
  end

  def eval(env)
    env.lookup(@name)
  end
end

class UnaryNode < AstNode
  def initialize(op, expr)
    super(:unary)
    @op = op
    @expr = expr
  end

  def eval(env)
    val = @expr.eval(env)
    case @op
    when :neg
      0 - val
    when :len
      if val == nil
        0
      else
        val.bytesize
      end
    else
      val
    end
  end
end

class BinNode < AstNode
  def initialize(op, left, right)
    super(:bin)
    @op = op
    @left = left
    @right = right
  end

  def eval(env)
    a = @left.eval(env)
    b = @right.eval(env)
    case @op
    when :add
      a + b
    when :sub
      a - b
    when :mul
      a * b
    when :mod
      if b == 0
        raise(EvalError, 'divzero')
      end
      a % b
    when :lt
      a < b
    when :eq
      a == b
    else
      nil
    end
  end
end

class IfNode < AstNode
  def initialize(cond, yes_branch, no_branch)
    super(:if)
    @cond = cond
    @yes_branch = yes_branch
    @no_branch = no_branch
  end

  def eval(env)
    if @cond.eval(env)
      @yes_branch.eval(env)
    else
      @no_branch.eval(env)
    end
  end
end

class LetNode < AstNode
  def initialize(name, expr, body)
    super(:let)
    @name = name
    @expr = expr
    @body = body
  end

  def eval(env)
    child = EnvFrame.new(env)
    child.bind(@name, @expr.eval(env))
    @body.eval(child)
  end
end

class FnNode < AstNode
  def initialize(param, body)
    super(:fn)
    @param = param
    @body = body
  end

  def eval(env)
    ClosureVal.new(@param, @body, env)
  end
end

class CallNode < AstNode
  def initialize(callee, arg)
    super(:call)
    @callee = callee
    @arg = arg
  end

  def eval(env)
    fn = @callee.eval(env)
    arg = @arg.eval(env)
    if fn == nil
      raise(EvalError, 'nil_call')
    end
    fn.apply(arg)
  end
end

class TryNode < AstNode
  def initialize(expr, fallback)
    super(:try)
    @expr = expr
    @fallback = fallback
  end

  def eval(env)
    begin
      @expr.eval(env)
    rescue EvalError
      @fallback.eval(env)
    end
  end
end

k_mul_3 = BinNode.new(:mul, VarNode.new('k'), LitNode.new(3))
k_plus_bias = BinNode.new(:add, k_mul_3, VarNode.new('bias'))
step_body = BinNode.new(:mod, k_plus_bias, VarNode.new('denom'))
STEP_FN = FnNode.new('k', step_body)

c0 = CallNode.new(VarNode.new('step'), VarNode.new('x'))
c1 = CallNode.new(VarNode.new('step'), BinNode.new(:add, VarNode.new('x'), LitNode.new(1)))
c2 = CallNode.new(VarNode.new('step'), BinNode.new(:add, VarNode.new('x'), LitNode.new(2)))
c3 = CallNode.new(VarNode.new('step'), BinNode.new(:sub, VarNode.new('x'), LitNode.new(2)))
branch_call = IfNode.new(BinNode.new(:lt, VarNode.new('x'), LitNode.new(10)), c2, c3)
part1 = BinNode.new(:add, c0, c1)
part2 = BinNode.new(:add, UnaryNode.new(:len, VarNode.new('label')), branch_call)
try_body = BinNode.new(:add, part1, part2)
fallback = BinNode.new(:add, BinNode.new(:mul, VarNode.new('x'), LitNode.new(7)), UnaryNode.new(:len, VarNode.new('label')))
label_expr = BinNode.new(:add, VarNode.new('prefix'), VarNode.new('suffix'))
PROGRAM = LetNode.new('step', STEP_FN, LetNode.new('label', label_expr, TryNode.new(try_body, fallback)))

PREFIXES = ['alpha', 'beta', 'gamma', 'delta', 'epsilon']
SUFFIXES = [':v1', ':v2', ':v3', ':v4']

# timed
checksum = 0
i = 0
while i < 600
  root = EnvFrame.new(nil)
  root.bind('x', i % 23)
  root.bind('bias', (i * 5 + 3) % 19)
  if i % 15 == 0
    denom = 0
  else
    denom = 11 + (i % 13)
  end
  root.bind('denom', denom)
  root.bind('prefix', PREFIXES[i % 5])
  root.bind('suffix', SUFFIXES[i % 4])
  res = PROGRAM.eval(root)
  checksum = (checksum * 131 + res + i) % 1000003
  i = i + 1
end
checksum
