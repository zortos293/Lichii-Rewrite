import struct


def metadata(program):
    data = bytearray(0x340)
    struct.pack_into("<4s8xBxBB", data, 0, b"META", 7, 33, 2)
    struct.pack_into("<I16s", data, 0x1c, 0x20000, b"Synthetic")
    struct.pack_into("<4I", data, 0x70, 0x80, 0x40, 0x100, 0x240)
    struct.pack_into("<4s12xQ", data, 0x80, b"ACI0", program)
    struct.pack_into("<4s", data, 0x300, b"ACID")
    return data


def module(code, index):
    size = 0x10000
    data = bytearray(0x100)
    struct.pack_into("<4s12xIII", data, 0, b"NSO0", len(data), 0, size)
    data[0x40:0x60] = bytes([index + 1]) * 32
    return data + code[index * size:(index + 1) * size]
