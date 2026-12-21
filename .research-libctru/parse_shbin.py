import struct
import sys

path = sys.argv[1]
data = open(path, 'rb').read()
words = struct.unpack('<%dI' % (len(data) // 4), data)
print(path, 'bytes', len(data), 'DVLEs', words[1])
print('DVLP codeSize', words[6], 'opdescSize', words[8])
for n in range(words[1]):
    base = words[2 + n]
    d = words[base // 4:]
    print('DVLE', n, 'offset', hex(base), 'type', (d[1] >> 16) & 0xff,
          'main', d[2], 'end', d[3])
    const_off = d[6]
    const_count = d[7]
    print('constant table', hex(const_off), const_count)
    for i in range(const_count):
        entry = base + const_off + i * 20
        typ, ident = struct.unpack_from('<HH', data, entry)
        print('  const type=%d id=%d' % (typ, ident))
    uniform_off = d[12]
    uniform_count = d[13]
    symbol_off = d[14]
    print('uniform table', hex(uniform_off), uniform_count, 'symbols', hex(symbol_off))
    for i in range(uniform_count):
        entry = base + uniform_off + i * 8
        symbol, start, end = struct.unpack_from('<IHH', data, entry)
        name_at = base + symbol_off + symbol
        name = data[name_at:data.find(b'\0', name_at)].decode('ascii', 'replace')
        print('  %-20s start=%d end=%d symbol=%#x' % (name, start, end, symbol))
    out_off = d[10]
    out_count = d[11]
    for i in range(out_count):
        entry = base + out_off + i * 8
        typ, reg, mask = struct.unpack_from('<HHB', data, entry)
        print('  out type=%d reg=%d mask=%#x' % (typ, reg, mask))
