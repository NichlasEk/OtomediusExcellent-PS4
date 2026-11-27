set confirm off
set debuginfod enabled off
set pagination off
set print thread-events off
break __imp__xstart
run
python
import struct
import os
from pathlib import Path

root = Path.cwd()
offs = [int(x) for x in (root / "offsets.txt").read_text().split()]
inferior = gdb.selected_inferior()
base = int(gdb.parse_and_eval("$rsi"))
ctx = int(gdb.parse_and_eval("$rdi"))

def reg(ctx, i):
    return int.from_bytes(inferior.read_memory(ctx + offs[i],8), "little")

(root / "image.bin").write_bytes(inferior.read_memory(base+0x82000000,0x2720000))
print("entry r1=%08x r3=%08x r4=%08x r13=%08x lr=%08x" % tuple(reg(ctx, i) for i in range(5)))
header = base + 0x30010000
length = int.from_bytes(inferior.read_memory(header + 8, 4), "big")
assert 24 < length <= 65536
(root / "header.bin").write_bytes(inferior.read_memory(header, length))
loc = int.from_bytes(inferior.read_memory(base + 0x82000628, 4), "big")
loader = int.from_bytes(inferior.read_memory(base + loc, 4), "big")
assert loc == 0x30008000 and 0x30000000 <= loader <= 0x30010000 - 92
loader_data = inferior.read_memory(base + loader, 92)
assert int.from_bytes(loader_data[88:92], "big") == 0x30010000
(root / "loader.bin").write_bytes(struct.pack(">I", loader) + loader_data)
print("loader slot=%08x entry=%08x" % (loc, loader))
pcr = base + reg(ctx,3)
pcr_data = bytearray(inferior.read_memory(pcr, 0x2d8))
pcr_data[0x38:0x40] = b"\0" * 8
(root / "pcr.bin").write_bytes(pcr_data)
print("pcr tls=%08x stack=%08x-%08x thread=%08x" % (
   int.from_bytes(pcr_data[:4], "big"), int.from_bytes(pcr_data[0x74:0x78], "big"),
   int.from_bytes(pcr_data[0x70:0x74], "big"), int.from_bytes(pcr_data[0x100:0x104], "big")))
count = 0
limit = int(os.environ.get("OTOMEDIUS_TRACE_IMPORTS", "100"))
skip = set(os.environ.get("OTOMEDIUS_TRACE_SKIP", "").split(","))
class ImportReturn(gdb.FinishBreakpoint):
    def __init__(self, ctx, name, base_ptr, size_ptr):
        super().__init__(gdb.newest_frame(), internal=True)
        self.ctx, self.name, self.base_ptr, self.size_ptr = ctx, name, base_ptr, size_ptr
    def stop(self):
        print("result", self.name, "%08x" % reg(self.ctx, 1),
              [word(p) for p in (self.base_ptr, self.size_ptr) if p])
        return False
def word(addr):
    return "%08x" % int.from_bytes(inferior.read_memory(base+addr, 4), "big")

class ImportBreakpoint(gdb.Breakpoint):
    def stop(self):
        global count
        count += 1
        ctx = int(gdb.parse_and_eval("$rdi"))
        print("import %02d %s r3=%08x r4=%08x lr=%08x" %
              (count, self.location, reg(ctx,1) & 0xffffffff, reg(ctx,2) & 0xffffffff, reg(ctx,4) & 0xffffffff))
        if count < limit:
            name = self.location
            a, b = reg(ctx,1) & 0xffffffff, reg(ctx,2) & 0xffffffff
            if name.endswith("NtAllocateVirtualMemory"):
                args = [int.from_bytes(inferior.read_memory(ctx + offs[2] + i * 8,8), "little") for i in range(1,4)]
                print("alloc",word(a),word(b),*[hex(x) for x in args])
                ImportReturn(ctx,name,a,b)
            elif name.endswith(("XexGetProcedureAddress", "XexLoadImage", "NtCreateEvent", "ExCreateThread",
                                "MmAllocatePhysicalMemoryEx", "VdInitializeRingBuffer")):
                extra = [
                    int.from_bytes(inferior.read_memory(ctx + offs[2] + i * 8, 8), "little")
                    for i in range(1, 6)
                ]
                print("args", name, " ".join(f"r{i+5}={v & 0xffffffff:08x}" for i, v in enumerate(extra)))
                output = 0
                if name.endswith(("NtCreateEvent", "ExCreateThread")):
                    output = a
                elif name.endswith("XexGetProcedureAddress"):
                    output = extra[0]
                elif name.endswith("XexLoadImage"):
                    output = extra[1]
                ImportReturn(ctx, name, output, 0)
            elif name.endswith("RtlInitAnsiString") and b:
                text = bytes(inferior.read_memory(base + (b & 0xffffffff), 128)).split(b"\0", 1)[0]
                print("ansi", repr(text))
                ImportReturn(ctx, name, 0, 0)
            elif name.endswith(("ObOpenObjectByName", "NtCreateMutant")):
                attributes = (a if name.endswith("ObOpenObjectByName") else b) & 0xffffffff
                if attributes:
                    parts = struct.unpack(">III", inferior.read_memory(base + attributes, 12))
                    print("object", name, *(f"{part:08x}" for part in parts))
                ImportReturn(ctx, name, 0, 0)
            elif name.endswith(("NtOpenFile", "NtCreateFile")):
                r5 = int.from_bytes(inferior.read_memory(ctx + offs[2] + 8, 8), "little") & 0xffffffff
                if r5:
                    obj = bytes(inferior.read_memory(base + r5, 12))
                    root_handle, string_ptr, attributes = struct.unpack(">III", obj)
                    if string_ptr:
                        size, maximum, address = struct.unpack(">HHI", inferior.read_memory(base + string_ptr, 8))
                        if 0 < size <= maximum and size <= 512:
                            print("file", f"root={root_handle:08x} attributes={attributes:08x}",
                                  repr(bytes(inferior.read_memory(base + address, size))))
                ImportReturn(ctx, name, a, 0)
            else:
                ImportReturn(ctx,name,0,0)
        return count == limit
for symbol in (root / "trace-symbols.txt").read_text().splitlines():
    if symbol.removeprefix("__imp__") not in skip:
        ImportBreakpoint(symbol, internal=True)
end
continue
quit
