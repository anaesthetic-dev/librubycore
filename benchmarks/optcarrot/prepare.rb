# Build fixtures in an empty working directory. Only the pinned lib/ is needed.
require "optcarrot"

frames, slices = ARGV.map { |s| Integer(s) }
clock = Optcarrot::PPU::RP2C02_HVSYNC_0

# Silent mapper 0 cartridge. Set the palette, reset the scroll address, enable
# the background, then exercise indexed RAM, wrapping arithmetic and dispatch.
program = []
[[6, 0x3f], [6, 0], [7, 0x0f], [7, 0x21], [6, 0], [6, 0], [1, 10]].each do |port, byte|
  program.push(0xa9, byte, 0x8d, port, 0x20) # LDA #byte; STA $2000+port
end
program.push(0xa2, 0)                         # LDX #0
loop_start = program.size
program.push(0xe6, 0x10, 0xa5, 0x10, 0x49, 0x5a, # INC $10; LDA $10; EOR #$5a
             0x24, 0x10, 0x2a, 0x95, 0x40,       # BIT $10; ROL A; STA $40,X
             0xe8, 0x4c, loop_start, 0x80)       # INX; JMP
prg = program.pack("C*").ljust(0x4000, "\xea".b)
prg[-6, 6] = [0x8000].pack("v") * 3
tile = ([0xaa, 0x55] * 4 + [0] * 8).pack("C*")
File.binwrite("probe.nes", "NES\x1a\x01\x01".ljust(16, "\0") + prg + tile * 512)

File.write("full.rb", <<~CODE)
  require "optcarrot"
  nes = Optcarrot::NES.new(["--headless", "--quiet", "probe.nes"])
  nes.reset
  #{frames}.times { nes.step }
  pixels = nes.ppu.output_pixels
  raise "incomplete frame" unless pixels.length == 61440
  checksum = 1
  pixels.each { |p| checksum = (checksum * 257 + p) % 1000000007 }
  nes.cpu.ram.each { |b| checksum = (checksum * 257 + b) % 1000000007 }
  nes.dispose
  checksum
CODE

# Independent oracle: use upstream CPU.new, mappings, reset and all 256 handlers.
# The isolated workload has no interrupts or devices. Writes to video go nowhere.
cpu = Optcarrot::CPU.new(Optcarrot::Config.new(loglevel: 0))
cpu.add_mappings(0x8000..0xffff, Array.new(0x8000) + prg.bytes * 2, nil)
apu = Object.new
def apu.do_clock
  Optcarrot::FOREVER_CLOCK
end
cpu.apu = apu
cpu.boot
slices.times do
  cpu.next_frame_clock = clock
  cpu.run
  cpu.vsync
end
state = %i[@_pc @_a @_x @_p_nz @_p_c @_p_v @clk @clk_total].map { |key| cpu.instance_variable_get(key) }
puts (state + cpu.ram).reduce(1) { |h, n| (h * 257 + n) % 1000000007 }

# Import the exact methods used by the cartridge, including the nested
# post-test loops in CPU#run. No rewrites of the dispatch or instruction bodies.
klass = Optcarrot::CPU
methods = %i[boot next_frame_clock= run do_clock vsync fetch peek16 store
             r_op w_op rw_op imm abs read_write zpg zpg_x zpg_reg store_mem
             store_zpg a_op _lda _ldx _sta _eor _bit _rol _inc _inx _jmp_a]
source = methods.map do |name|
  path, line = klass.instance_method(name).source_location
  lines = File.readlines(path)
  last = (line...lines.length).find { |i| lines[i] == "    end\n" } or raise "unclosed #{name}"
  lines[(line - 1)..last].join
end
constants = (%i[RESET_VECTOR NMI_VECTOR IRQ_VECTOR] + (1..8).map { |i| "CLK_#{i}" })
File.write("cpu.rb", <<~CODE)
  module Optcarrot
    FOREVER_CLOCK = #{Optcarrot::FOREVER_CLOCK}
    class Device
      def loglevel
        0
      end
      def do_clock
        FOREVER_CLOCK
      end
      def [](address, value)
        nil
      end
    end
    class CPU
      #{constants.map { |key| "#{key} = #{klass.const_get(key)}" }.join("\n")}
      DISPATCH = []
      #{klass::DISPATCH.each_with_index.map { |args, i| "DISPATCH[#{i}] = #{args.inspect}" }.join("\n")}
      #{source.join("\n")}
      def initialize
        @conf = @apu = Device.new
        @store = []
        @store[0x2001] = @store[0x2006] = @store[0x2007] = @apu
        @fetch = []
        prg = []
        i = 0x8000
        #{program.inspect}.each do |b|
          prg[i] = b
          @fetch[i] = prg
          i += 1
        end
        @fetch[0xfffc] = @fetch[0xfffd] = prg
        prg[0xfffc] = 0
        prg[0xfffd] = 0x80
        @ppu_sync = false
      end
      def measure
        @ram = []
        2048.times { @ram << 0xff }
        @_a = @_x = @_y = @clk_total = @clk_target = 0
        @_p_nz = 1
        @_p_c = @_p_v = 0
        @clk_irq = @clk_nmi = FOREVER_CLOCK
        boot
        #{slices}.times do
          self.next_frame_clock = #{clock}
          run
          vsync
        end
        h = 1
        [@_pc, @_a, @_x, @_p_nz, @_p_c, @_p_v, @clk, @clk_total].each { |n| h = (h * 257 + n) % 1000000007 }
        @ram.each { |n| h = (h * 257 + n) % 1000000007 }
        h
      end
    end
  end
  cpu = Optcarrot::CPU.new
  # timed
  cpu.measure
CODE
