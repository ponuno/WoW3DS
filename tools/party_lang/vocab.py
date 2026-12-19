"""P7.2 shared vocabulary.

The 98-character TinyStories vocabulary (sorted character list of TinyStories-valid.txt)
as embedded in the upstream C inference (`C Inference/main.c`, `vocab[]`). Keeping this
exact list means the Pure GRU TinyStories checkpoint can be fine-tuned without remapping
embedding rows, and the C runtime never disagrees with Python about ordering.

The WoW3DS corpus uses only the ASCII subset; unknown characters are mapped to space and
counted by the corpus validator.
"""

VOCAB = [
    "\n", " ", "!", '"', "#", "$", "&", "'",
    "(", ")", "*", "+", ",", "-", ".", "/",
    "0", "1", "2", "3", "4", "5", "6", "7",
    "8", "9", ":", ";", "<", ">", "?", "A",
    "B", "C", "D", "E", "F", "G", "H", "I",
    "J", "K", "L", "M", "N", "O", "P", "Q",
    "R", "S", "T", "U", "V", "W", "X", "Y",
    "Z", "a", "b", "c", "d", "e", "f", "g",
    "h", "i", "j", "k", "l", "m", "n", "o",
    "p", "q", "r", "s", "t", "u", "v", "w",
    "x", "y", "z", "|", "\u00ad", "\u00b4", "\u00e9", "\u00f1",
    "\u200a", "\u200b", "\u2013", "\u2014", "\u2018", "\u2019", "\u201c", "\u201d",
    "\u2026", " \U0001f393",
]

assert len(VOCAB) == 98, f"expected 98 TinyStories characters, got {len(VOCAB)}"
STOI = {c: i for i, c in enumerate(VOCAB)}

# The corpus is English-first and must stay inside the model's character set. Tags use
# '<' and '>' (both present in the vocabulary) instead of square brackets.
ASCII_SAFE = set(" \n!\"#$&'()*+,-./0123456789:;<>?ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz|")

# Multi-character vocabulary entries (UTF-8 sequences in the C table) are not used by the
# game corpus; the runtime still stores their rows for checkpoint compatibility.
MULTI = [c for c in VOCAB if len(c) > 1]


def encode(text, unk=" "):
    out = []
    unknown = []
    for ch in text:
        idx = STOI.get(ch)
        if idx is None:
            unknown.append(ch)
            idx = STOI[unk]
        out.append(idx)
    return out, unknown


def decode(ids):
    return "".join(VOCAB[i] for i in ids if 0 <= i < len(VOCAB))


def validate_text(text):
    bad = sorted({ch for ch in text if ch not in STOI})
    return bad
