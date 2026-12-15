"""Offline control. Pass the phase A rand16k as argv[1]. No mount or socket."""
from pathlib import Path
from struct import pack, unpack
from subprocess import Popen, PIPE
import sys

if not __debug__:
    raise RuntimeError('assertions required')
p = Popen(['./control'], stdin=PIPE, stdout=PIPE)
tag = 0

def string(b):
    return pack('<H', len(b)) + b

def rpc(t, data, error=None):
    global tag
    tag = 65535 if t == 100 else (tag + 1) % 65536
    p.stdin.write(pack('<IBH', len(data)+7, t, tag) + data)
    p.stdin.flush()
    length, typ, echoed = unpack('<IBH', p.stdout.read(7))
    assert 7 <= length <= 4096 and echoed == tag
    body = p.stdout.read(length-7)
    assert len(body) == length-7
    if error:
        assert typ == 107 and body == string(error)
        print(f'T{t} tag={tag} -> R{typ} {error.decode()}')
    else:
        assert typ == t+1
    return body

def opened(fid, parts, mode):
    walk = rpc(110, pack('<IIH', 1, fid, len(parts)) + b''.join(map(string, parts)))
    assert unpack('<H', walk[:2])[0] == len(parts)
    assert unpack('<I', rpc(112, pack('<IB', fid, mode))[13:])[0] == 4072

def write(fid, offset, data, error=None):
    ret = rpc(118, pack('<IQI', fid, offset, len(data)) + data, error)
    if not error:
        assert ret == pack('<I', len(data))

def read(fid, expected):
    for i in range(0, len(expected), 4072):
        chunk = expected[i:i+4072]
        assert rpc(116, pack('<IQI', fid, i, 4072)) == pack('<I', len(chunk)) + chunk
    assert rpc(116, pack('<IQI', fid, len(expected), 1)) == bytes(4)

assert rpc(100, pack('<I', 8192) + string(b'9P2000')) == pack('<I', 4096) + string(b'9P2000')
rpc(104, pack('<II', 1, 0xffffffff) + string(b'u') + string(b''))
led = [b'gpio', b'led']
opened(2, led, 2)
opened(3, [b'scratch'], 2)
def bad_led(value, prior):
    opened(4, led, 1)
    rpc(126, pack('<IHHHIBIQIIIQ', 4, 49, 47, 65535, 0xffffffff, 255, 0xffffffff, 0xffffffffffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0) + bytes(8))
    write(4, 0, value, b'Invalid argument')
    rpc(120, pack('<I', 4))
    read(2, prior)
    print('led', repr(value), 'unchanged', repr(prior))

write(2, 0, b'0\n')
bad_led(b'2\n', b'0\n')
data = Path(sys.argv[1]).read_bytes()
assert len(data) == 16384
for i in range(0, len(data), 4072):
    write(3, i, data[i:i+4072])
read(3, data)
for off, size in [(16384, 4072), (20456, 24)]:
    write(3, off, b'x'*size, b'No space left on device')
    read(3, data)
    print('scratch', off, size, 'unchanged 16384')
write(2, 0, b'1\n')
for val in [b'11', b'x', b'10', b'1\n\n']:
    bad_led(val, b'1\n')
p.stdin.close()
assert p.wait() == 0
