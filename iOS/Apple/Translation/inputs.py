"""Read disc metadata and fingerprint PowerPC load segments."""
import hashlib
import struct


def metadata(path):
    data = path.read_bytes()
    if data[:4] != b'\x00PSF':
        raise ValueError(f'Bad SFO header in {path}')
    names, values, count = struct.unpack_from('<III', data, 8)
    result = {}
    for i in range(count):
        key, kind, size, capacity, offset = struct.unpack_from('<HHIII', data, 20 + i * 16)
        name = data[names + key:].split(b'\0', 1)[0].decode()
        if name in ('TITLE_ID', 'APP_VER'):
            result[name] = data[values + offset:values + offset + size].rstrip(b'\0').decode()
    return result


def fingerprint(path):
    data = path.read_bytes()
    if data[:6] != b'\x7fELF\x02\x02' or data[18:20] != b'\x00\x15':
        raise ValueError('Expected PowerPC64 ELF')
    table, = struct.unpack_from('>Q', data, 32)
    width, count = struct.unpack_from('>HH', data, 54)
    if width != 56 or table + count * width > len(data):
        raise ValueError('Invalid program header table')
    digest = hashlib.sha256(data[24:32])
    for i in range(count):
        start = table + i * width
        header = data[start:start + width]
        kind, _, offset, _, _, size, _, _ = struct.unpack('>II6Q', header)
        if kind == 1:
            if offset + size > len(data):
                raise ValueError('Truncated segment')
            digest.update(header[16:24] + header[32:48])
            digest.update(data[offset:offset + size])
    return digest.hexdigest()
