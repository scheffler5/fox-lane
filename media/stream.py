# SPDX-License-Identifier: Apache-2.0
"""Transcribe while downloading: a thread fetches the audio in byte ranges, the decoder consumes it as it
arrives, and each block (cut at a quiet spot) goes to the GPU without waiting for the rest of the file."""
import io
import threading
import time

import av
import numpy as np

RATE = 16000
CHUNK = 1024 * 1024


class Download(io.RawIOBase):
    """A read-only, non-seekable file that fills up while it is being read."""

    def __init__(self, ydl, url, headers, max_bytes):
        super().__init__()
        self.data, self.pos, self.done, self.error, self.stop = bytearray(), 0, False, None, False
        self.ready = threading.Condition()
        self.seconds = 0.0
        threading.Thread(target=self._fetch, args=(ydl, url, headers or {}, max_bytes), daemon=True).start()

    def _fetch(self, ydl, url, headers, max_bytes):
        from yt_dlp.networking import Request
        from yt_dlp.networking.exceptions import HTTPError
        start, offset = time.time(), 0
        try:
            while not self.stop:
                response = ydl.urlopen(Request(url, headers={**headers, "Range": f"bytes={offset}-{offset + CHUNK - 1}"}))
                partial, got = response.status == 206, 0
                while not self.stop and (piece := response.read(65536)):
                    got += len(piece)
                    with self.ready:
                        self.data += piece
                        self.ready.notify_all()
                    if len(self.data) > max_bytes:
                        raise ValueError("audio exceeds the size limit")
                offset += got
                if not partial or got < CHUNK:  # the server ignored the range, or this was the last one
                    break
        except HTTPError as e:
            if e.status != 416:  # 416: the file ended exactly on a chunk boundary
                self.error = e
        except Exception as e:
            self.error = e
        finally:
            self.seconds = time.time() - start
            with self.ready:
                self.done = True
                self.ready.notify_all()

    def readable(self):
        return True

    def readinto(self, out):
        with self.ready:
            while self.pos >= len(self.data) and not self.done:
                self.ready.wait()
            if self.error:
                raise self.error
            piece = self.data[self.pos:self.pos + len(out)]
        out[:len(piece)] = piece
        self.pos += len(piece)
        return len(piece)


def quiet_cut(audio, search_s=5, window_s=0.2):
    """Index of the quietest window in the last search_s seconds."""
    window, begin = int(window_s * RATE), max(0, len(audio) - search_s * RATE)
    energy = [(float(np.square(audio[i:i + window]).mean()), i) for i in range(begin, len(audio) - window, window // 2)]
    return min(energy)[1] + window // 2 if energy else len(audio)


def blocks(source, block_s):
    """Yields (offset_seconds, float32 mono 16 kHz audio) as soon as each block is decodable."""
    resampler = av.AudioResampler(format="s16", layout="mono", rate=RATE)
    pending, size, offset = [], 0, 0
    with av.open(source, mode="r") as container:
        for frame in container.decode(audio=0):
            for out in resampler.resample(frame):
                piece = out.to_ndarray().reshape(-1).astype(np.float32) / 32768
                pending.append(piece)
                size += len(piece)
            if size >= block_s * RATE:
                audio = np.concatenate(pending)
                cut = quiet_cut(audio)
                yield offset / RATE, audio[:cut]
                offset += cut
                pending, size = [audio[cut:]], len(audio) - cut
    if size:
        yield offset / RATE, np.concatenate(pending)


def decode(path):
    """Whole file as float32 mono 16 kHz. Done here because faster-whisper's own decoder breaks on av 19."""
    parts = [audio for _, audio in blocks(path, 600)]
    return np.concatenate(parts) if parts else np.zeros(0, dtype=np.float32)


def transcribe_while_downloading(pipeline, ydl, info, language, block_s, max_bytes):
    """Returns (segments, language, duration_s, timings)."""
    start = time.time()
    source = Download(ydl, info["url"], info.get("http_headers"), max_bytes)
    segments, duration, timings = [], 0.0, {}
    language = language[:2] or None
    try:
        for offset, audio in blocks(io.BufferedReader(source, 65536), block_s):
            found, result = pipeline.transcribe(audio, batch_size=16, beam_size=5, language=language)
            found = [(offset + s.start, s.text.strip()) for s in found if s.text.strip()]
            if found:
                language = language or result.language  # fixed after the first block with speech
                timings.setdefault("first_text_s", round(time.time() - start, 1))
            segments += found
            duration = offset + len(audio) / RATE
    finally:
        source.stop = True
    if source.error:
        raise source.error
    timings["download_s"] = round(source.seconds, 1)
    timings["stream_total_s"] = round(time.time() - start, 1)
    return segments, language or "?", duration, timings
