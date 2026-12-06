from dataclasses import dataclass

MAGIC = b'\xaa\x55'
MIN_LENGTH = 9
MAX_LENGTH = 0xffff
ACK_REQUIRED = 0x80
RESPONSE = 0x40


@dataclass(frozen=True)
class Packet:
    sequence: int
    flags: int
    command: int
    payload: bytes


def checksum(data: bytes) -> int:
    return (sum(data) & 0xff) ^ 0x33


def _range(name: str, value: int, maximum: int) -> None:
    if not isinstance(value, int) or not 0 <= value <= maximum:
        raise ValueError(f'{name} must be an integer in 0..{maximum}')


def build_packet(command: int, sequence: int, flags: int = 0,
                 payload: bytes = b'') -> bytes:
    """Serialize raw fields; sequence and flags are chosen by the caller."""
    _range('command', command, 0xff)
    _range('sequence', sequence, 0xffff)
    _range('flags', flags, 0xff)
    if not isinstance(payload, (bytes, bytearray, memoryview)):
        raise TypeError('payload must be bytes-like')
    payload = bytes(payload)
    length = len(payload) + MIN_LENGTH
    if length > MAX_LENGTH:
        raise ValueError('payload exceeds the 16-bit wire length')
    prefix = (MAGIC + length.to_bytes(2, 'big') + sequence.to_bytes(2, 'big')
              + bytes((flags, command)) + payload)
    return prefix + bytes((checksum(prefix),))


def parse_packet(data: bytes) -> Packet:
    """Parse exactly one complete frame, rejecting trailing bytes and corruption."""
    data = bytes(data)
    if len(data) < MIN_LENGTH or data[:2] != MAGIC:
        raise ValueError('invalid frame header')
    if int.from_bytes(data[2:4], 'big') != len(data):
        raise ValueError('frame length mismatch')
    if checksum(data[:-1]) != data[-1]:
        raise ValueError('checksum mismatch')
    return Packet(int.from_bytes(data[4:6], 'big'), data[6], data[7], data[8:-1])


class Sequence:
    """Uint16 counter; initial zero is recovered from RAM init at 0x0806eb78."""
    def __init__(self, initial: int = 0):
        _range('initial', initial, 0xffff)
        self.value = initial

    def next(self) -> int:
        value = self.value
        self.value = (value + 1) & 0xffff
        return value


def encode_upgrade_status(status: int, sequence: int) -> bytes:
    _range('status', status, 0xff)
    return build_packet(0xe3, sequence, ACK_REQUIRED, bytes((status,)))


def encode_state_request(sequence: int) -> bytes:
    """Boot all-properties/state request: 0x82 with no payload (0x0804ef9c)."""
    return build_packet(0x82, sequence, ACK_REQUIRED)


def encode_version_request(sequence: int) -> bytes:
    """MCU version query: 0x91 with no payload (0x0804e350)."""
    return build_packet(0x91, sequence, ACK_REQUIRED)


def encode_set_properties(payload: bytes, sequence: int) -> bytes:
    return build_packet(0x83, sequence, ACK_REQUIRED, payload)


def decode_response(packet: Packet) -> dict:
    if not packet.flags & RESPONSE:
        raise ValueError('response flag is not set')
    return dict(sequence=packet.sequence, flags=packet.flags,
                command=packet.command, payload=packet.payload)


def decode_version_response(packet: Packet) -> dict:
    if packet.command != 0x91 or not packet.flags & RESPONSE:
        raise ValueError('expected a 0x91 response')
    if len(packet.payload) != 9:
        raise ValueError('version response requires exactly 9 payload bytes')
    return dict(word0=int.from_bytes(packet.payload[:4], 'big'),
                word1=int.from_bytes(packet.payload[4:8], 'big'),
                tag=packet.payload[8])


class StreamParser:
    def __init__(self, max_length: int = MAX_LENGTH):
        _range('max_length', max_length, MAX_LENGTH)
        if max_length < MIN_LENGTH:
            raise ValueError('max_length must allow a complete header')
        self.max_length = max_length
        self.buffer = bytearray()

    def feed(self, data: bytes) -> list[Packet]:
        self.buffer.extend(data)
        packets = []
        while True:
            start = self.buffer.find(MAGIC)
            if start < 0:
                self.buffer[:] = b'\xaa' if self.buffer[-1:] == b'\xaa' else b''
                break
            del self.buffer[:start]
            if len(self.buffer) < 4:
                break
            length = int.from_bytes(self.buffer[2:4], 'big')
            if not MIN_LENGTH <= length <= self.max_length:
                del self.buffer[0]
                continue
            if len(self.buffer) < length:
                break
            try:
                packet = parse_packet(self.buffer[:length])
            except ValueError:
                del self.buffer[0]
                continue
            packets.append(packet)
            del self.buffer[:length]
        return packets
