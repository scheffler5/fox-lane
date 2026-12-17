# SPDX-License-Identifier: Apache-2.0
"""Transcribe audio files with faster-whisper on the GPU and report speed.

  python transcribe.py FILE [FILE ...]      # MODEL env var overrides the model (default large-v3-turbo)
"""
import os, subprocess, sys, threading, time

from faster_whisper import WhisperModel


def gpu_mb():
    return int(subprocess.check_output(["nvidia-smi", "--query-gpu=memory.used", "--format=csv,noheader,nounits"]).split()[0])


def main():
    peak = [gpu_mb()]
    base = peak[0]

    def watch():
        while True:
            peak[0] = max(peak[0], gpu_mb())
            time.sleep(0.5)

    threading.Thread(target=watch, daemon=True).start()
    name = os.environ.get("MODEL", "large-v3-turbo")
    t = time.time()
    model = WhisperModel(name, device="cuda", compute_type="int8_float16")
    print(f"model {name} loaded in {time.time() - t:.1f}s (first run includes the download)")
    for path in sys.argv[1:]:
        t = time.time()
        segments, info = model.transcribe(path, vad_filter=True)
        segments = list(segments)  # transcription is lazy
        dt = time.time() - t
        print(f"\n{os.path.basename(path)}: {info.duration:.0f}s of audio ({info.language}) in {dt:.1f}s = "
              f"{info.duration / dt:.0f}x real time, {len(segments)} segments")
        for s in segments[:4]:
            print(f"  [{int(s.start) // 60}:{int(s.start) % 60:02}] {s.text.strip()}")
    print(f"\nGPU memory: {base} MB before, {peak[0]} MB peak")


if __name__ == "__main__":
    main()
