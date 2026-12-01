"""A recording as the program plays it: IMA ADPCM, mono, at the recording's own rate (port/3ds/voice.c).

The mods' recordings are Ogg Vorbis at about 240 kbps. Decoding them took the Old 3DS's game core a fifth of its time
or more, which it doesn't have to spare in the heaviest scenes (the cargo ship, field 502 after the cockpit, on the
console 2026-12-01: the voice broke up below the game, the game and music suffered above it). IMA ADPCM is 4 bits a
sample, a fifth smaller than these Vorbis streams, and decoding it costs the 3DS next to nothing.

The record: "FF9I", u32 rate, u32 frames, u16 channels (1), u16 block bytes, then the blocks as a WAV file's IMA
ADPCM data has them (each: s16 sample, u8 step index, u8 0, then (block bytes - 4) bytes of 4-bit codes, low nibble
first, 1 + 2 x (block bytes - 4) samples a block; the last block may be cut short).

The Vorbis decoding and the ADPCM encoding are libsndfile's (soundfile): the desktop builder bundles it, and the web
builder's copy of a pack is converted when its site is built (voice.prepare_web), so a browser does no decoding."""
import io
import struct

MAGIC = b'FF9I'
HEAD = struct.Struct('<4sIIHH')
CHUNK = 65536


class CodecError(Exception):
    pass


def is_record(data):
    return data[:4] == MAGIC


def seconds(record):
    """a record's length in seconds"""
    _, rate, frames, _, _ = HEAD.unpack_from(record, 0)
    return frames / rate if rate else None


def available():
    try:
        import soundfile  # noqa: F401
        return True
    except (ImportError, OSError):
        return False


def encode(ogg):
    """an Ogg Vorbis stream as a record (CodecError if it can't be read). libsndfile doesn't know these streams'
    lengths (it reports one without end), so they are read a chunk at a time to the first short one."""
    import numpy as np
    import soundfile as sf
    try:
        parts, total = [], 0
        with sf.SoundFile(io.BytesIO(ogg)) as s:
            rate, channels = s.samplerate, s.channels
            limit = rate * 600  # (ten minutes: no line is near it; a stream that never ends is no recording)
            while True:
                b = s.read(CHUNK, dtype='int16', always_2d=True)
                parts.append(b)
                total += len(b)
                if len(b) < CHUNK:
                    break
                if total > limit:
                    raise CodecError('a recording without end')
    except (RuntimeError, sf.LibsndfileError) as e:
        raise CodecError(str(e)) from e
    x = np.concatenate(parts) if parts else np.zeros((0, channels), dtype='int16')
    if channels > 1:  # (one channel: the program plays a line mono)
        x = (x.astype('int32').sum(axis=1) // channels).astype('int16')
    else:
        x = x[:, 0]
    if not len(x):
        raise CodecError('no sound')
    out = io.BytesIO()
    sf.write(out, x, rate, format='WAV', subtype='IMA_ADPCM')
    wav = out.getvalue()
    block, data = _wav_ima(wav)
    return HEAD.pack(MAGIC, rate, len(x), 1, block) + data


def _wav_ima(wav):
    """(block bytes, the data chunk) of a mono IMA ADPCM WAV file"""
    if wav[:4] != b'RIFF' or wav[8:12] != b'WAVE':
        raise CodecError('not a WAV file')
    at, block, data = 12, None, None
    while at + 8 <= len(wav):
        cid, size = wav[at:at + 4], struct.unpack_from('<I', wav, at + 4)[0]
        body = wav[at + 8:at + 8 + size]
        if cid == b'fmt ':
            fmt, channels, _, _, block = struct.unpack_from('<HHIIH', body, 0)
            if fmt != 0x11 or channels != 1:
                raise CodecError('not mono IMA ADPCM')
        elif cid == b'data':
            data = body
        at += 8 + size + (size & 1)
    if block is None or data is None:
        raise CodecError('no IMA ADPCM data')
    return block, data


# ---- decoding (the tests', and what the program does: port/3ds/voice.c ima_block) ----

STEPS = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
         107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
         876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
         5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
         27086, 29794, 32767]
INDEX = [-1, -1, -1, -1, 2, 4, 6, 8]


def decode(record):
    """a record's samples (a list of ints)"""
    _, rate, frames, _, block = HEAD.unpack_from(record, 0)
    data, out = record[HEAD.size:], []
    for b in range(0, len(data), block):
        blk = data[b:b + block]
        if len(blk) < 4:
            break
        pred, idx = struct.unpack_from('<hB', blk, 0)
        out.append(pred)
        for byte in blk[4:]:
            for code in (byte & 15, byte >> 4):
                step = STEPS[idx]
                diff = step >> 3
                if code & 4:
                    diff += step
                if code & 2:
                    diff += step >> 1
                if code & 1:
                    diff += step >> 2
                pred = max(-32768, min(32767, pred - diff if code & 8 else pred + diff))
                idx = max(0, min(88, idx + INDEX[code & 7]))
                out.append(pred)
    return out[:frames]
