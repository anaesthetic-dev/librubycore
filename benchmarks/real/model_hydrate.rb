# Multi-class ORM-style hydration exceeding 64 distinct ivar shapes (>120 shapes).
module Validatable
  def valid?(strict: false)
    @valid_checks = @valid_checks + 1
    if strict
      @score > 0
    else
      @score >= 0
    end
  end
end

class BaseModel
  include Validatable

  def initialize(row)
    @id = row['id']
    @score = row['score']
    @tag = row['tag']
    @valid_checks = 0
  end

  def summary(weight: 1)
    @id + @score * weight + @tag.bytesize
  end

  alias_method(:metric, :summary)
end

class Model01 < BaseModel; def initialize(r); super(r); @m01_a=r['a']; @m01_b=r['b']; @m01_c=r['c']; @m01_d=r['d']; end; def summary(weight: 1); super(weight: weight)+@m01_a+@m01_b+@m01_c+@m01_d; end; end
class Model02 < BaseModel; def initialize(r); super(r); @m02_a=r['a']; @m02_b=r['b']; @m02_c=r['c']; @m02_d=r['d']; end; def summary(weight: 1); super(weight: weight)+@m02_a+@m02_b+@m02_c+@m02_d; end; end
class Model03 < BaseModel; def initialize(r); super(r); @m03_a=r['a']; @m03_b=r['b']; @m03_c=r['c']; @m03_d=r['d']; end; def summary(weight: 1); super(weight: weight)+@m03_a+@m03_b+@m03_c+@m03_d; end; end
class Model04 < BaseModel; def initialize(r); super(r); @m04_a=r['a']; @m04_b=r['b']; @m04_c=r['c']; @m04_d=r['d']; end; def summary(weight: 1); super(weight: weight)+@m04_a+@m04_b+@m04_c+@m04_d; end; end
class Model05 < BaseModel; def initialize(r); super(r); @m05_a=r['a']; @m05_b=r['b']; @m05_c=r['c']; @m05_d=r['d']; end; def summary(weight: 1); super(weight: weight)+@m05_a+@m05_b+@m05_c+@m05_d; end; end
class Model06 < BaseModel; def initialize(r); super(r); @m06_a=r['a']; @m06_b=r['b']; @m06_c=r['c']; @m06_d=r['d']; end; def summary(weight: 1); super(weight: weight)+@m06_a+@m06_b+@m06_c+@m06_d; end; end
class Model07 < BaseModel; def initialize(r); super(r); @m07_a=r['a']; @m07_b=r['b']; @m07_c=r['c']; @m07_d=r['d']; end; def summary(weight: 1); super(weight: weight)+@m07_a+@m07_b+@m07_c+@m07_d; end; end
class Model08 < BaseModel; def initialize(r); super(r); @m08_a=r['a']; @m08_b=r['b']; @m08_c=r['c']; @m08_d=r['d']; end; def summary(weight: 1); super(weight: weight)+@m08_a+@m08_b+@m08_c+@m08_d; end; end
class Model09 < BaseModel; def initialize(r); super(r); @m09_a=r['a']; @m09_b=r['b']; @m09_c=r['c']; @m09_d=r['d']; end; def summary(weight: 1); super(weight: weight)+@m09_a+@m09_b+@m09_c+@m09_d; end; end
class Model10 < BaseModel; def initialize(r); super(r); @m10_a=r['a']; @m10_b=r['b']; @m10_c=r['c']; @m10_d=r['d']; end; def summary(weight: 1); super(weight: weight)+@m10_a+@m10_b+@m10_c+@m10_d; end; end
class Model11 < BaseModel; def initialize(r); super(r); @m11_a=r['a']; @m11_b=r['b']; @m11_c=r['c']; @m11_d=r['d']; @m11_e=r['e']; end; def summary(weight: 1); super(weight: weight)+@m11_a+@m11_b+@m11_c+@m11_d+@m11_e; end; end
class Model12 < BaseModel; def initialize(r); super(r); @m12_a=r['a']; @m12_b=r['b']; @m12_c=r['c']; @m12_d=r['d']; @m12_e=r['e']; end; def summary(weight: 1); super(weight: weight)+@m12_a+@m12_b+@m12_c+@m12_d+@m12_e; end; end
class Model13 < BaseModel; def initialize(r); super(r); @m13_a=r['a']; @m13_b=r['b']; @m13_c=r['c']; @m13_d=r['d']; @m13_e=r['e']; end; def summary(weight: 1); super(weight: weight)+@m13_a+@m13_b+@m13_c+@m13_d+@m13_e; end; end
class Model14 < BaseModel; def initialize(r); super(r); @m14_a=r['a']; @m14_b=r['b']; @m14_c=r['c']; @m14_d=r['d']; @m14_e=r['e']; end; def summary(weight: 1); super(weight: weight)+@m14_a+@m14_b+@m14_c+@m14_d+@m14_e; end; end
class Model15 < BaseModel; def initialize(r); super(r); @m15_a=r['a']; @m15_b=r['b']; @m15_c=r['c']; @m15_d=r['d']; @m15_e=r['e']; end; def summary(weight: 1); super(weight: weight)+@m15_a+@m15_b+@m15_c+@m15_d+@m15_e; end; end
class Model16 < BaseModel; def initialize(r); super(r); @m16_a=r['a']; @m16_b=r['b']; @m16_c=r['c']; @m16_d=r['d']; @m16_e=r['e']; end; def summary(weight: 1); super(weight: weight)+@m16_a+@m16_b+@m16_c+@m16_d+@m16_e; end; end
class Model17 < BaseModel; def initialize(r); super(r); @m17_a=r['a']; @m17_b=r['b']; @m17_c=r['c']; @m17_d=r['d']; @m17_e=r['e']; end; def summary(weight: 1); super(weight: weight)+@m17_a+@m17_b+@m17_c+@m17_d+@m17_e; end; end
class Model18 < BaseModel; def initialize(r); super(r); @m18_a=r['a']; @m18_b=r['b']; @m18_c=r['c']; @m18_d=r['d']; @m18_e=r['e']; end; def summary(weight: 1); super(weight: weight)+@m18_a+@m18_b+@m18_c+@m18_d+@m18_e; end; end
class Model19 < BaseModel; def initialize(r); super(r); @m19_a=r['a']; @m19_b=r['b']; @m19_c=r['c']; @m19_d=r['d']; @m19_e=r['e']; end; def summary(weight: 1); super(weight: weight)+@m19_a+@m19_b+@m19_c+@m19_d+@m19_e; end; end
class Model20 < BaseModel; def initialize(r); super(r); @m20_a=r['a']; @m20_b=r['b']; @m20_c=r['c']; @m20_d=r['d']; @m20_e=r['e']; end; def summary(weight: 1); super(weight: weight)+@m20_a+@m20_b+@m20_c+@m20_d+@m20_e; end; end

MODELS = [Model01, Model02, Model03, Model04, Model05, Model06, Model07, Model08, Model09, Model10, Model11, Model12, Model13, Model14, Model15, Model16, Model17, Model18, Model19, Model20]
TAGS = ['red', 'green', 'blue', 'amber', 'slate', 'ivory']

# timed
items = []
i = 0
while i < 1600
  klass = MODELS[i % 20]
  row = {'id' => i, 'score' => (i * 13 + 7) % 101, 'tag' => TAGS[i % 6], 'a' => i % 11}
  row['b'] = (i * 3) % 17
  row['c'] = (i * 5) % 19
  row['d'] = (i * 7) % 23
  row['e'] = (i * 11) % 29
  obj = klass.new(row)
  if i % 97 == 0
    def obj.bonus
      13
    end
  end
  items.push(obj)
  i = i + 1
end

grouped = items.each_with_object({}) { |obj, acc|
  if obj.valid?(strict: true)
    val = obj.metric(weight: 2)
    if obj.respond_to?(:bonus)
      val = val + obj.bonus
    end
    key = 'g:' + (val % 16).to_s
    prev = acc[key]
    if prev == nil
      prev = 0
    end
    acc[key] = prev + val
  end
}

first_big = items.find { |obj| obj.summary(weight: 2) > 1700 }
if first_big == nil
  checksum = 0
else
  checksum = first_big.summary(weight: 1)
end
grouped.each { |k, v|
  checksum = (checksum + k.bytesize * 17 + v) % 1000003
}
checksum
