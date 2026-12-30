# Scaled ORM hydration stress: 40 leaf classes, 4-tier inheritance, prepend +
# 2 included modules, >400 ivar shapes, multi-keyword super chains, nested
# associations, late dynamic ivars, and rare singleton/super overrides.
module Auditable
  def initialize(row, tenant: 0)
    @audit_rev = tenant + 1
    super(row, tenant: tenant)
  end

  def score_total(weight: 1, bias: 0)
    super(weight: weight, bias: bias) + @audit_rev
  end
end

module Validatable
  def valid?(strict: false, floor: 0)
    @valid_checks = @valid_checks + 1
    if strict
      @score > floor
    else
      @score >= floor
    end
  end
end

module Scorable
  def base_score(weight: 1, bias: 0)
    @id + @score * weight + @tag.bytesize + @meta.weight + bias
  end
end

class Meta
  def initialize(tenant, weight, kind)
    @tenant = tenant
    @weight = weight
    @kind = kind
  end

  def weight
    @weight + @tenant
  end
end

class BaseRecord
  prepend Auditable
  include Validatable
  include Scorable

  def initialize(row, tenant: 0)
    @id = row['id']
    @score = row['score']
    @tag = row['tag']
    @valid_checks = 0
    @meta = Meta.new(tenant, row['w'], row['k'])
  end

  def score_total(weight: 1, bias: 0)
    base_score(weight: weight, bias: bias)
  end

  alias_method(:metric, :score_total)
end

class OrderRecord < BaseRecord
  def initialize(row, tenant: 0)
    super(row, tenant: tenant)
    @ord_qty = row['x']
    @ord_fee = row['y']
  end

  def score_total(weight: 1, bias: 0)
    super(weight: weight, bias: bias) + @ord_qty * 2 + @ord_fee
  end
end

class InvoiceRecord < BaseRecord
  def initialize(row, tenant: 0)
    super(row, tenant: tenant)
    @inv_tax = row['x']
    @inv_disc = row['y']
  end

  def score_total(weight: 1, bias: 0)
    super(weight: weight, bias: bias) + @inv_tax + @inv_disc * 3
  end
end

class LedgerRecord < BaseRecord
  def initialize(row, tenant: 0)
    super(row, tenant: tenant)
    @led_dr = row['x']
    @led_cr = row['y']
  end

  def score_total(weight: 1, bias: 0)
    super(weight: weight, bias: bias) + @led_dr + @led_cr
  end
end

class ShipmentRecord < BaseRecord
  def initialize(row, tenant: 0)
    super(row, tenant: tenant)
    @shp_zone = row['x']
    @shp_cost = row['y']
  end

  def score_total(weight: 1, bias: 0)
    super(weight: weight, bias: bias) + @shp_zone * 3 + @shp_cost
  end
end

class Rec01 < OrderRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r01_a=r['a']; @r01_b=r['b']; @r01_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r01_a+@r01_b+@r01_c; end; end
class Rec02 < OrderRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r02_a=r['a']; @r02_b=r['b']; @r02_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r02_a+@r02_b+@r02_c; end; end
class Rec03 < OrderRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r03_a=r['a']; @r03_b=r['b']; @r03_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r03_a+@r03_b+@r03_c; end; end
class Rec04 < OrderRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r04_a=r['a']; @r04_b=r['b']; @r04_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r04_a+@r04_b+@r04_c; end; end
class Rec05 < OrderRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r05_a=r['a']; @r05_b=r['b']; @r05_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r05_a+@r05_b+@r05_c; end; end
class Rec06 < OrderRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r06_a=r['a']; @r06_b=r['b']; @r06_c=r['c']; @r06_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r06_a+@r06_b+@r06_c+@r06_d; end; end
class Rec07 < OrderRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r07_a=r['a']; @r07_b=r['b']; @r07_c=r['c']; @r07_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r07_a+@r07_b+@r07_c+@r07_d; end; end
class Rec08 < OrderRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r08_a=r['a']; @r08_b=r['b']; @r08_c=r['c']; @r08_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r08_a+@r08_b+@r08_c+@r08_d; end; end
class Rec09 < OrderRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r09_a=r['a']; @r09_b=r['b']; @r09_c=r['c']; @r09_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r09_a+@r09_b+@r09_c+@r09_d; end; end
class Rec10 < OrderRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r10_a=r['a']; @r10_b=r['b']; @r10_c=r['c']; @r10_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r10_a+@r10_b+@r10_c+@r10_d; end; end

class Rec11 < InvoiceRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r11_a=r['a']; @r11_b=r['b']; @r11_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r11_a+@r11_b+@r11_c; end; end
class Rec12 < InvoiceRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r12_a=r['a']; @r12_b=r['b']; @r12_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r12_a+@r12_b+@r12_c; end; end
class Rec13 < InvoiceRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r13_a=r['a']; @r13_b=r['b']; @r13_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r13_a+@r13_b+@r13_c; end; end
class Rec14 < InvoiceRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r14_a=r['a']; @r14_b=r['b']; @r14_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r14_a+@r14_b+@r14_c; end; end
class Rec15 < InvoiceRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r15_a=r['a']; @r15_b=r['b']; @r15_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r15_a+@r15_b+@r15_c; end; end
class Rec16 < InvoiceRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r16_a=r['a']; @r16_b=r['b']; @r16_c=r['c']; @r16_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r16_a+@r16_b+@r16_c+@r16_d; end; end
class Rec17 < InvoiceRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r17_a=r['a']; @r17_b=r['b']; @r17_c=r['c']; @r17_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r17_a+@r17_b+@r17_c+@r17_d; end; end
class Rec18 < InvoiceRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r18_a=r['a']; @r18_b=r['b']; @r18_c=r['c']; @r18_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r18_a+@r18_b+@r18_c+@r18_d; end; end
class Rec19 < InvoiceRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r19_a=r['a']; @r19_b=r['b']; @r19_c=r['c']; @r19_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r19_a+@r19_b+@r19_c+@r19_d; end; end
class Rec20 < InvoiceRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r20_a=r['a']; @r20_b=r['b']; @r20_c=r['c']; @r20_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r20_a+@r20_b+@r20_c+@r20_d; end; end

class Rec21 < LedgerRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r21_a=r['a']; @r21_b=r['b']; @r21_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r21_a+@r21_b+@r21_c; end; end
class Rec22 < LedgerRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r22_a=r['a']; @r22_b=r['b']; @r22_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r22_a+@r22_b+@r22_c; end; end
class Rec23 < LedgerRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r23_a=r['a']; @r23_b=r['b']; @r23_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r23_a+@r23_b+@r23_c; end; end
class Rec24 < LedgerRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r24_a=r['a']; @r24_b=r['b']; @r24_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r24_a+@r24_b+@r24_c; end; end
class Rec25 < LedgerRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r25_a=r['a']; @r25_b=r['b']; @r25_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r25_a+@r25_b+@r25_c; end; end
class Rec26 < LedgerRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r26_a=r['a']; @r26_b=r['b']; @r26_c=r['c']; @r26_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r26_a+@r26_b+@r26_c+@r26_d; end; end
class Rec27 < LedgerRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r27_a=r['a']; @r27_b=r['b']; @r27_c=r['c']; @r27_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r27_a+@r27_b+@r27_c+@r27_d; end; end
class Rec28 < LedgerRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r28_a=r['a']; @r28_b=r['b']; @r28_c=r['c']; @r28_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r28_a+@r28_b+@r28_c+@r28_d; end; end
class Rec29 < LedgerRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r29_a=r['a']; @r29_b=r['b']; @r29_c=r['c']; @r29_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r29_a+@r29_b+@r29_c+@r29_d; end; end
class Rec30 < LedgerRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r30_a=r['a']; @r30_b=r['b']; @r30_c=r['c']; @r30_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r30_a+@r30_b+@r30_c+@r30_d; end; end

class Rec31 < ShipmentRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r31_a=r['a']; @r31_b=r['b']; @r31_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r31_a+@r31_b+@r31_c; end; end
class Rec32 < ShipmentRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r32_a=r['a']; @r32_b=r['b']; @r32_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r32_a+@r32_b+@r32_c; end; end
class Rec33 < ShipmentRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r33_a=r['a']; @r33_b=r['b']; @r33_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r33_a+@r33_b+@r33_c; end; end
class Rec34 < ShipmentRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r34_a=r['a']; @r34_b=r['b']; @r34_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r34_a+@r34_b+@r34_c; end; end
class Rec35 < ShipmentRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r35_a=r['a']; @r35_b=r['b']; @r35_c=r['c']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r35_a+@r35_b+@r35_c; end; end
class Rec36 < ShipmentRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r36_a=r['a']; @r36_b=r['b']; @r36_c=r['c']; @r36_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r36_a+@r36_b+@r36_c+@r36_d; end; end
class Rec37 < ShipmentRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r37_a=r['a']; @r37_b=r['b']; @r37_c=r['c']; @r37_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r37_a+@r37_b+@r37_c+@r37_d; end; end
class Rec38 < ShipmentRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r38_a=r['a']; @r38_b=r['b']; @r38_c=r['c']; @r38_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r38_a+@r38_b+@r38_c+@r38_d; end; end
class Rec39 < ShipmentRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r39_a=r['a']; @r39_b=r['b']; @r39_c=r['c']; @r39_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r39_a+@r39_b+@r39_c+@r39_d; end; end
class Rec40 < ShipmentRecord; def initialize(r, tenant: 0); super(r, tenant: tenant); @r40_a=r['a']; @r40_b=r['b']; @r40_c=r['c']; @r40_d=r['d']; end; def score_total(weight: 1, bias: 0); super(weight: weight, bias: bias)+@r40_a+@r40_b+@r40_c+@r40_d; end; end

class BaseRecord
  def attach_late(note, flag, order)
    if order == 0
      @note = note
      @flag = flag
    else
      @flag = flag
      @note = note
    end
  end

  def late_score
    n = @note
    f = @flag
    ns = if n == nil; 0; else; n.bytesize; end
    fs = if f == nil; 0; else; f; end
    ns + fs
  end
end

RECORDS = [
  Rec01, Rec02, Rec03, Rec04, Rec05, Rec06, Rec07, Rec08, Rec09, Rec10,
  Rec11, Rec12, Rec13, Rec14, Rec15, Rec16, Rec17, Rec18, Rec19, Rec20,
  Rec21, Rec22, Rec23, Rec24, Rec25, Rec26, Rec27, Rec28, Rec29, Rec30,
  Rec31, Rec32, Rec33, Rec34, Rec35, Rec36, Rec37, Rec38, Rec39, Rec40
]
TAGS = ['red', 'green', 'blue', 'amber', 'slate', 'ivory', 'cobalt', 'ochre']
NOTES = ['ok', 'rush', 'vip', 'hold']

def build_row(i)
  row = {'id' => i, 'score' => (i * 13 + 7) % 107, 'tag' => TAGS[i % 8], 'w' => (i % 9) + 1}
  row['k'] = i % 5
  row['x'] = (i * 3) % 17
  row['y'] = (i * 5) % 19
  row['a'] = i % 11
  row['b'] = (i * 7) % 23
  row['c'] = (i * 11) % 29
  row['d'] = (i * 13) % 31
  row
end

# timed
items = []
i = 0
while i < 3200
  klass = RECORDS[i % 40]
  row = build_row(i)
  obj = klass.new(row, tenant: i % 7)
  if i % 5 == 0
    obj.attach_late(NOTES[i % 4], i % 13, i % 2)
  end
  if i % 97 == 0
    def obj.bonus
      13
    end
  end
  if i % 313 == 0
    def obj.score_total(weight: 1, bias: 0)
      super(weight: weight, bias: bias) + 7
    end
  end
  items.push(obj)
  i = i + 1
end

idx = 0
grouped = items.each_with_object({}) { |obj, acc|
  idx = idx + 1
  if obj.valid?(strict: idx % 3 != 0, floor: 5)
    val = obj.score_total(weight: 2, bias: idx % 5) + obj.metric(weight: 1, bias: 0) + obj.late_score
    if obj.respond_to?(:bonus)
      val = val + obj.bonus
    end
    key = 'g:' + (val % 32).to_s
    prev = acc[key]
    if prev == nil
      prev = 0
    end
    acc[key] = prev + val
  end
}

first_big = items.find { |obj| obj.score_total(weight: 2) > 3500 }
if first_big == nil
  checksum = 0
else
  checksum = first_big.score_total(weight: 1)
end
grouped.each { |k, v|
  checksum = (checksum + k.bytesize * 17 + v) % 1000003
}
checksum
