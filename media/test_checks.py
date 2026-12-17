# SPDX-License-Identifier: Apache-2.0
"""The checks that keep an invented summary away from the agent. No GPU or network needed."""
import sys

import worker

T = ("I wrote 90 pages over 72 hours. The Panic Monster wakes up when a deadline gets close, and what he does "
     "there is to say how much the monkey likes easy things.")

assert not worker.mentioned("what does the speaker say about bitcoin?", T)
assert not worker.mentioned("how much did he say about taxes?", T)
assert worker.mentioned("what happens when a deadline gets close?", T)
assert worker.mentioned("what does he say about the monkey?", T)
assert worker.unsupported('He says "I would not touch it with a ten-foot pole" about 2017.', T) == [
    "I would not touch it with a ten-foot pole", "2017"]
assert worker.unsupported('[1:47] He wrote 90 pages in 72 hours: "the Panic Monster wakes up".\n1. monkey', T) == []
print("ok", file=worker.OUT, flush=True)
