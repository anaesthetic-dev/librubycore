class Hash
  def merge(*others, &resolver)
    copy = {}
    each { |key, value| copy[key] = value }
    others.each do |other|
      other.each do |key, value|
        value = resolver.call(key, copy[key], value) if resolver && copy.key?(key)
        copy[key] = value
      end
    end
    copy
  end

  def dup
    merge
  end
end

module Enumerable
  def flat_map
    result = []
    each do |element|
      part = yield element
      if part.is_a?(Array)
        result.concat(part)
      else
        result << part
      end
    end
    result
  end

  def min
    first = true
    best = nil
    each do |v|
      if first || v < best
        first = false
        best = v
      end
    end
    best
  end

  def max
    first = true
    best = nil
    each do |v|
      if first || v > best
        first = false
        best = v
      end
    end
    best
  end
end

class Regexp
  def initialize(source)
    @source = source
  end
  attr_reader :source
end

module Enumerable
  def all?(&predicate)
    each do |v|
      return false unless predicate ? predicate.call(v) : v
    end
    true
  end
end

class String
  def %(values)
    if values.is_a?(Array)
      sprintf(self, *values)
    else
      sprintf(self, values)
    end
  end
end
