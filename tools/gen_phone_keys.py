"""The text keys the phone's GXT has and the PC's has not (touch tips, the checkpoint notice): their hashes, sorted.
    python gen_phone_keys.py <the APK> <the PC's text\\american.gxt> <PhoneOnlyKeys.h>"""
import struct
import sys
import zipfile


def keys(gxt):
    """the hashes of every table's keys (TABL: 12-byte entries of a name and an offset; TKEY: an offset and a hash each)"""
    out = set()
    i = gxt.find(b'TABL')
    for k in range(struct.unpack_from('<I', gxt, i + 4)[0] // 12):
        name = gxt[i + 8 + k * 12:i + 16 + k * 12].split(b'\0')[0]
        off = struct.unpack_from('<I', gxt, i + 16 + k * 12)[0]
        p = off if name == b'MAIN' else off + 8
        assert gxt[p:p + 4] == b'TKEY', name
        for e in range(struct.unpack_from('<I', gxt, p + 4)[0] // 8):
            out.add(struct.unpack_from('<I', gxt, p + 12 + e * 8)[0])
    return out


apk, pc, out = sys.argv[1:4]
phone = keys(zipfile.ZipFile(apk).read('assets/text/american.gxt'))
only = sorted(phone - keys(open(pc, 'rb').read()))
assert 300 < len(only) < 3000, len(only)
assert 0xDC027F99 in only  # "Checkpoint Save": the notice a PC showed as question marks (27.11)
with open(out, 'w', encoding='utf-8', newline='\n') as f:
    f.write('#pragma once\n')
    f.write('// The keys of the phone\'s texts the PC\'s GXT has not, by their hashes in rising order: the touch controls\' tips of\n')
    f.write('// the missions and the phone\'s own notices. Made by tools/gen_phone_keys.py from the APK\'s and the PC\'s\n')
    f.write('// american.gxt (the other languages have the same keys).\n')
    f.write('#include <cstdint>\n\nnamespace coop::game {\n\n')
    f.write('constexpr uint32_t kPhoneOnlyKeys[] = {\n')
    for i in range(0, len(only), 8):
        f.write('    ' + ', '.join('0x%08X' % h for h in only[i:i + 8]) + ',\n')
    f.write('};\n\n}  // namespace coop::game\n')
print(len(only), 'keys')
