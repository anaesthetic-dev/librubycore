# Compiled by tools/prelude.c (--symbol rb_gem_demo) with zero external Ruby.
module DemoGem
  def self.combine(x)
    native_mul(x, 3) + 6
  end
end

DemoAuto = DemoGem.combine(12)
