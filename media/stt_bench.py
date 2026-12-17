# SPDX-License-Identifier: Apache-2.0
"""Speech-to-text speed and word error rate on public datasets, one system per run.

  python stt_bench.py SYSTEM en=DIR pt=DIR

SYSTEM: openai (reference openai-whisper), fw-seq (faster-whisper defaults), fw-batch5, fw-batch1 (ours).
en=DIR is LibriSpeech dev-clean, pt=DIR is FLEURS pt_br (dev.tsv + dev/*.wav). The first UTTERANCES files
of each are joined into one long recording, as a talk would be. WER is computed with jiwer.
"""
import csv, glob, json, os, re, subprocess, sys, threading, time

import jiwer
import numpy as np

UTTERANCES, RATE, MODEL = 150, 16000, "large-v3-turbo"


def load(lang, root):
    import soundfile as sf
    files, refs = [], []
    if lang == "en":
        for trans in sorted(glob.glob(root + "/**/*.trans.txt", recursive=True)):
            for line in open(trans):
                uid, text = line.strip().split(" ", 1)
                files.append(os.path.join(os.path.dirname(trans), uid + ".flac"))
                refs.append(text)
    else:
        for row in csv.reader(open(root + "/dev.tsv"), delimiter="\t", quoting=csv.QUOTE_NONE):
            files.append(f"{root}/dev/{row[1]}")
            refs.append(row[2])
    gap = np.zeros(RATE // 2, dtype=np.float32)
    audio = []
    for f in files[:UTTERANCES]:
        audio += [sf.read(f, dtype="float32")[0], gap]
    return np.concatenate(audio), " ".join(refs[:UTTERANCES])


def normalize(text):
    return " ".join(re.sub(r"[^\w' ]+", " ", text.lower()).split())


def engine(system):
    if system == "openai":
        import whisper
        model = whisper.load_model("turbo", device="cuda")
        return lambda a, lang: model.transcribe(a, language=lang)["text"]
    from faster_whisper import BatchedInferencePipeline, WhisperModel
    model = WhisperModel(MODEL, device="cuda", compute_type="int8_float16")
    if system == "fw-seq":
        return lambda a, lang: " ".join(s.text for s in model.transcribe(a, language=lang)[0])
    batched, beam = BatchedInferencePipeline(model), int(system[-1])
    return lambda a, lang: " ".join(s.text for s in batched.transcribe(a, language=lang, batch_size=16, beam_size=beam)[0])


def main():
    system, sets = sys.argv[1], dict(a.split("=", 1) for a in sys.argv[2:])
    peak = [0]

    def watch():
        while True:
            used = subprocess.check_output(["nvidia-smi", "--query-gpu=memory.used", "--format=csv,noheader,nounits"])
            peak[0] = max(peak[0], int(used.split()[0]))
            time.sleep(0.5)

    threading.Thread(target=watch, daemon=True).start()
    t = time.time()
    run = engine(system)
    load_s = time.time() - t
    for lang, root in sets.items():
        audio, ref = load(lang, root)
        run(audio[:RATE * 30], lang)  # warm-up
        t = time.time()
        hyp = run(audio, lang)
        dt = time.time() - t
        print(json.dumps({"system": system, "lang": lang, "audio_s": round(len(audio) / RATE), "time_s": round(dt, 1),
                          "x_realtime": round(len(audio) / RATE / dt), "wer_pct": round(100 * jiwer.wer(normalize(ref), normalize(hyp)), 2),
                          "load_s": round(load_s, 1), "gpu_peak_mb": peak[0]}), flush=True)


if __name__ == "__main__":
    main()
