"""Wire protocol between the watch and the gateway (version 1).

Every frame is: type (1 byte) | payload length (4 bytes, big endian) | payload.
The watch is deliberately dumb: it records audio, shows text, plays audio and sends feedback.
See docs/PROTOCOL.md.
"""

import struct
from dataclasses import dataclass
from enum import IntEnum

VERSION = 1
HEADER = struct.Struct(">BI")
MAX_PAYLOAD = 256 * 1024


class FrameType(IntEnum):
    HELLO = 1        # watch -> gateway: utf-8 "device_id\0credential"
    AUDIO = 2        # watch -> gateway: raw PCM s16le, 16 kHz, mono, one chunk
    AUDIO_END = 3    # watch -> gateway: end of the utterance, empty payload
    FEEDBACK = 4     # watch -> gateway: 1 byte (1 = thumbs up, 0 = thumbs down) + run id (utf-8)
    TEXT = 5         # gateway -> watch: short answer for the screen (utf-8)
    AUDIO_REPLY = 6  # gateway -> watch: PCM s16le chunk of the spoken answer
    DONE = 7         # gateway -> watch: reply finished; payload = run id (utf-8)
    ERROR = 8        # gateway -> watch: utf-8 message
    NOTICE = 9       # gateway -> watch, unprompted: 1 byte severity (0 info, 1 warning, 2 critical) + utf-8 text


class ProtocolError(ValueError):
    pass


@dataclass(frozen=True)
class Frame:
    type: FrameType
    payload: bytes = b""


def encode(frame):
    if len(frame.payload) > MAX_PAYLOAD:
        raise ProtocolError("payload too large")
    return HEADER.pack(int(frame.type), len(frame.payload)) + frame.payload


def decode(buffer):
    """Take one frame from the start of `buffer`. Returns (frame, rest) or (None, buffer) if incomplete."""
    if len(buffer) < HEADER.size:
        return None, buffer
    kind, size = HEADER.unpack_from(buffer)
    if size > MAX_PAYLOAD:
        raise ProtocolError("payload too large")
    try:
        kind = FrameType(kind)
    except ValueError:
        raise ProtocolError(f"unknown frame type {kind}") from None
    end = HEADER.size + size
    if len(buffer) < end:
        return None, buffer
    return Frame(kind, bytes(buffer[HEADER.size:end])), buffer[end:]


def hello(device_id, credential):
    return Frame(FrameType.HELLO, f"{device_id}\0{credential}".encode())


def parse_hello(frame):
    try:
        device_id, credential = frame.payload.decode().split("\0", 1)
    except (UnicodeDecodeError, ValueError):
        raise ProtocolError("malformed HELLO") from None
    return device_id, credential


def feedback(positive, run_id):
    return Frame(FrameType.FEEDBACK, bytes([1 if positive else 0]) + run_id.encode())


def parse_feedback(frame):
    if len(frame.payload) < 2:
        raise ProtocolError("malformed FEEDBACK")
    return frame.payload[0] == 1, frame.payload[1:].decode()


def notice(severity, text):
    return Frame(FrameType.NOTICE, bytes([severity]) + text.encode())


def parse_notice(frame):
    if len(frame.payload) < 2 or frame.payload[0] > 2:
        raise ProtocolError("malformed NOTICE")
    return frame.payload[0], frame.payload[1:].decode()
