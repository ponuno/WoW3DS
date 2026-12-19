#!/usr/bin/env python3
"""w3gr.py - W3GR v1 tactical GRU container, INT8 quantisation and bit-exact reference.

The C++ runtime (net/offline/tactical_gru.cpp) and this module implement the same integer
expressions, so the golden vectors produced here are reproducible on the New 3DS:

  activation tables : 513 int16 Q14 entries, x = -8 + index/32
  encoder           : e[h] = clamp( ((sum_i x[i]*W[h][i] * 130) >> 7) >> encShift + B[h], 0, 16384 )
  gates             : z/r/n = sigmoid/tanh( ((sum w*x)/127 >> gateShift) + ((sum u*h)/127 >> gateShift) + bias )
  hidden            : h' = h + ((z * (n - h)) >> 14)
  policy            : score[o] = clamp( (sum W[o][h]*h)/127 >> outShift + B[o], -32767, 32767 )

Weights are INT8: the stored q represents q / (127 * 2^shift). Biases are Q14. Activations are
Q14. The Python `>>` on negative integers is floor division, which matches the C++ arithmetic
shift used on both x86 and ARM.
"""
import math
import os
import random
import struct
import sys

MAGIC = 0x52473357
VERSION = 1
HEADER = 96
IN = 64
H = 64
OUT = 8
FEATURE_LAYOUT = 2
FILE_BYTES = 96 + (IN * H) + (3 * H * H) * 2 + (OUT * H) + (H * 2 + 3 * H * 2 + OUT * 2)

ACT_LIMIT = 8 * 16384
ACT_SHIFT = 9
LUT_N = 513


def _sig_lut():
    out = []
    for i in range(LUT_N):
        x = -8.0 + i / 32.0
        v = int(round(16384.0 / (1.0 + math.exp(-x))))
        out.append(max(0, min(16384, v)))
    return out


def _tanh_lut():
    out = []
    for i in range(LUT_N):
        x = -8.0 + i / 32.0
        v = int(round(16384.0 * math.tanh(x)))
        out.append(max(-16384, min(16384, v)))
    return out


SIG = _sig_lut()
TANH = _tanh_lut()


def div127(n):
    return (n + 63) // 127 if n >= 0 else -((-n + 63) // 127)


def sigmoid(q14):
    q14 = max(-ACT_LIMIT, min(ACT_LIMIT, int(q14)))
    return SIG[(q14 + ACT_LIMIT) >> ACT_SHIFT]


def tanh(q14):
    q14 = max(-ACT_LIMIT, min(ACT_LIMIT, int(q14)))
    return TANH[(q14 + ACT_LIMIT) >> ACT_SHIFT]


def fnv(data):
    h = 2166136261
    for b in data:
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def _shift_for(values, cap=7):
    m = max((abs(v) for v in values), default=0.0)
    if m <= 1e-12:
        return 0
    s = 0
    while s < cap and m * (2 ** (s + 1)) <= 1.0:
        s += 1
    return s


def _quant(values, shift):
    scale = 127.0 * float(2 ** shift)
    return [max(-127, min(127, int(round(v * scale)))) for v in values]


def _q14(values):
    return [max(-32767, min(32767, int(round(v * 16384.0)))) for v in values]


def quantize(enc_w, enc_b, wx, wh, gb, out_w, out_b):
    """Float lists -> the exact integer payload of a W3GR file.

    enc_w: H x IN, wx/wh: 3 x H x H, gb: 3 x H, out_w: OUT x H.
    """
    enc_shift = _shift_for([v for row in enc_w for v in row])
    gshift = []
    for g in range(3):
        gshift.append(_shift_for([v for row in wx[g] for v in row] +
                                 [v for row in wh[g] for v in row]))
    out_shift = _shift_for([v for row in out_w for v in row])
    return {
        "enc_w": [_quant(row, enc_shift) for row in enc_w],
        "enc_b": _q14(enc_b),
        "wx": [[_quant(row, gshift[g]) for row in wx[g]] for g in range(3)],
        "wh": [[_quant(row, gshift[g]) for row in wh[g]] for g in range(3)],
        "gb": [_q14(row) for row in gb],
        "out_w": [_quant(row, out_shift) for row in out_w],
        "out_b": _q14(out_b),
        "enc_shift": enc_shift,
        "gshift": gshift,
        "out_shift": out_shift,
    }


def _bias_row(values, scale_shift):
    # Bias is unscaled Q14; kept for symmetry if a future exporter needs to rescale it.
    return [max(-32767, min(32767, int(round(v * 16384.0)))) for v in values]


def to_bytes(model):
    payload = bytearray()
    for row in model["enc_w"]:
        payload += struct.pack("<" + "b" * IN, *row)
    for v in model["enc_b"]:
        payload += struct.pack("<h", v)
    for g in range(3):
        for row in model["wx"][g]:
            payload += struct.pack("<" + "b" * H, *row)
    for g in range(3):
        for row in model["wh"][g]:
            payload += struct.pack("<" + "b" * H, *row)
    for g in range(3):
        for v in model["gb"][g]:
            payload += struct.pack("<h", v)
    for row in model["out_w"]:
        payload += struct.pack("<" + "b" * H, *row)
    for v in model["out_b"]:
        payload += struct.pack("<h", v)
    assert len(payload) == FILE_BYTES - HEADER, (len(payload), FILE_BYTES - HEADER)

    hdr = bytearray(HEADER)
    struct.pack_into("<I", hdr, 0, MAGIC)
    struct.pack_into("<H", hdr, 4, VERSION)
    struct.pack_into("<H", hdr, 6, HEADER)
    struct.pack_into("<H", hdr, 8, IN)
    struct.pack_into("<H", hdr, 10, H)
    struct.pack_into("<H", hdr, 12, OUT)
    struct.pack_into("<H", hdr, 14, FEATURE_LAYOUT)
    hdr[16] = 0       # gate order z, r, n
    hdr[17] = 14      # Q14 activations
    struct.pack_into("<I", hdr, 20, IN * H + 3 * H * H * 2 + OUT * H)
    struct.pack_into("<I", hdr, 24, H * 2 + 3 * H * 2 + OUT * 2)
    struct.pack_into("<I", hdr, 28, fnv(payload))
    struct.pack_into("<I", hdr, 32, int(model.get("train_samples", 0)))
    struct.pack_into("<I", hdr, 36, int(model.get("feature_hash", 0)))
    struct.pack_into("<I", hdr, 40, int(model.get("training_flags", 0)))
    struct.pack_into("<I", hdr, 44, int(model.get("created", 0)))
    hdr[48] = model["enc_shift"]
    hdr[49] = model["gshift"][0]
    hdr[50] = model["gshift"][1]
    hdr[51] = model["gshift"][2]
    hdr[52] = model["out_shift"]
    return bytes(hdr) + bytes(payload)


def from_bytes(blob):
    if len(blob) != FILE_BYTES:
        raise ValueError("W3GR size mismatch: %d != %d" % (len(blob), FILE_BYTES))
    magic, version, hdr, nin, width, nout, layout = struct.unpack_from("<IHHHHHH", blob, 0)
    if (magic, version, hdr, nin, width, nout, layout) != (MAGIC, VERSION, HEADER, IN, H, OUT, FEATURE_LAYOUT):
        raise ValueError("not a W3GR v1 model")
    if blob[16] != 0 or blob[17] != 14:
        raise ValueError("unsupported gate order/activation width")
    wb, bb, checksum = struct.unpack_from("<III", blob, 20)
    if wb != IN * H + 3 * H * H * 2 + OUT * H or bb != H * 2 + 3 * H * 2 + OUT * 2:
        raise ValueError("W3GR section sizes are invalid")
    if fnv(blob[HEADER:]) != checksum:
        raise ValueError("W3GR checksum mismatch")
    m = {"enc_shift": blob[48], "gshift": [blob[49], blob[50], blob[51]], "out_shift": blob[52],
         "train_samples": struct.unpack_from("<I", blob, 32)[0],
         "feature_hash": struct.unpack_from("<I", blob, 36)[0],
         "training_flags": struct.unpack_from("<I", blob, 40)[0],
         "created": struct.unpack_from("<I", blob, 44)[0]}
    at = HEADER
    m["enc_w"] = []
    for _ in range(H):
        m["enc_w"].append(list(struct.unpack_from("<" + "b" * IN, blob, at)))
        at += IN
    m["enc_b"] = list(struct.unpack_from("<" + "h" * H, blob, at))
    at += 2 * H
    m["wx"] = []
    for _ in range(3):
        rows = []
        for _ in range(H):
            rows.append(list(struct.unpack_from("<" + "b" * H, blob, at)))
            at += H
        m["wx"].append(rows)
    m["wh"] = []
    for _ in range(3):
        rows = []
        for _ in range(H):
            rows.append(list(struct.unpack_from("<" + "b" * H, blob, at)))
            at += H
        m["wh"].append(rows)
    m["gb"] = []
    for _ in range(3):
        m["gb"].append(list(struct.unpack_from("<" + "h" * H, blob, at)))
        at += 2 * H
    m["out_w"] = []
    for _ in range(OUT):
        m["out_w"].append(list(struct.unpack_from("<" + "b" * H, blob, at)))
        at += H
    m["out_b"] = list(struct.unpack_from("<" + "h" * OUT, blob, at))
    at += 2 * OUT
    if at != FILE_BYTES:
        raise ValueError("W3GR payload has trailing bytes")
    return m


def new_state():
    return [0] * H


def step(model, state, features):
    """One fixed-point GRU step. `state` is a mutable list of H Q14 values."""
    if len(features) != IN:
        raise ValueError("expected 64 features")
    e = []
    for row, bias in zip(model["enc_w"], model["enc_b"]):
        acc = 0
        for i in range(IN):
            acc += features[i] * row[i]
        v = (((acc * 130) >> 7) >> model["enc_shift"]) + bias
        e.append(0 if v < 0 else (16384 if v > 16384 else v))

    def dot_div127(w, x):
        return div127(sum(w[i] * x[i] for i in range(H)))

    z, r, rh = [0] * H, [0] * H, [0] * H
    for j in range(H):
        pz = (dot_div127(model["wx"][0][j], e) >> model["gshift"][0]) + \
             (dot_div127(model["wh"][0][j], state) >> model["gshift"][0]) + model["gb"][0][j]
        pr = (dot_div127(model["wx"][1][j], e) >> model["gshift"][1]) + \
             (dot_div127(model["wh"][1][j], state) >> model["gshift"][1]) + model["gb"][1][j]
        z[j] = sigmoid(pz)
        r[j] = sigmoid(pr)
        rh[j] = (r[j] * state[j]) >> 14
    for j in range(H):
        pn = (dot_div127(model["wx"][2][j], e) >> model["gshift"][2]) + \
             (dot_div127(model["wh"][2][j], rh) >> model["gshift"][2]) + model["gb"][2][j]
        n = tanh(pn)
        h = state[j]
        nxt = h + ((z[j] * (n - h)) >> 14)
        state[j] = max(-16384, min(16384, nxt))
    scores = []
    for o in range(OUT):
        acc = sum(model["out_w"][o][i] * state[i] for i in range(H))
        s = (div127(acc) >> model["out_shift"]) + model["out_b"][o]
        scores.append(max(-32767, min(32767, s)))
    return scores


def argmax(scores):
    return max(range(OUT), key=lambda i: scores[i])


def golden_text(model, cases):
    """cases: list of sequences (each a list of 64-int feature vectors)."""
    lines = ["# W3GR golden vectors v1: sequence, inputs(64), hidden(64 Q14), scores(8)"]
    for seq in cases:
        lines.append("seq %d" % len(seq))
        state = new_state()
        for x in seq:
            scores = step(model, state, x)
            lines.append("in " + ",".join(str(v) for v in x))
            lines.append("h " + ",".join(str(v) for v in state))
            lines.append("out " + ",".join(str(v) for v in scores))
    return "\n".join(lines) + "\n"


def verify_golden(model, text):
    bad = 0
    state = None
    seq_left = 0
    expect = 0
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        key, _, value = line.partition(" ")
        if key == "seq":
            state = new_state()
            seq_left = int(value)
            expect = 0
            continue
        if state is None:
            bad += 1
            continue
        if key == "in":
            expect = [int(v) for v in value.split(",")]
        elif key == "h":
            want = [int(v) for v in value.split(",")]
            got = step(model, state, expect)
            if got is None or state != want:
                bad += 1
            # the matching output line follows
            expect = got
        elif key == "out":
            want = [int(v) for v in value.split(",")]
            if expect != want:
                bad += 1
            seq_left -= 1
    return bad


def deterministic_model(seed=1, train_samples=0):
    """A reproducible, valid model for runtime/parity tests (not a trained policy)."""
    rnd = random.Random(seed)
    def mat(r, c, amp):
        return [[rnd.uniform(-amp, amp) for _ in range(c)] for _ in range(r)]
    enc_w = mat(H, IN, 0.45)
    enc_b = [rnd.uniform(-0.15, 0.15) for _ in range(H)]
    wx = [mat(H, H, 0.30) for _ in range(3)]
    wh = [mat(H, H, 0.30) for _ in range(3)]
    gb = [[rnd.uniform(-0.25, 0.25) for _ in range(H)] for _ in range(3)]
    out_w = mat(OUT, H, 0.40)
    out_b = [rnd.uniform(-0.1, 0.1) for _ in range(OUT)]
    m = quantize(enc_w, enc_b, wx, wh, gb, out_w, out_b)
    m["train_samples"] = int(train_samples)
    m["created"] = 1700000000
    return m


def sample_cases(seed=7, count=4, length=5):
    rnd = random.Random(seed)
    cases = []
    for _ in range(count):
        seq = []
        for _ in range(length):
            seq.append([rnd.randrange(0, 128) for _ in range(IN)])
        cases.append(seq)
    return cases


def main(argv):
    if len(argv) < 2:
        print("usage: w3gr.py --selftest out.w3gr [seed] | --inspect model.w3gr | --golden model.w3gr")
        return 2
    mode = argv[1]
    if mode == "--selftest":
        out = argv[2] if len(argv) > 2 else "party.w3gr"
        seed = int(argv[3]) if len(argv) > 3 else 1
        model = deterministic_model(seed)
        blob = to_bytes(model)
        with open(out, "wb") as f:
            f.write(blob)
        golden = golden_text(model, sample_cases(seed + 17))
        with open(out + ".golden", "w", encoding="ascii", newline="\n") as f:
            f.write(golden)
        print("W3GR %s: %d bytes, encShift %d, gateShift %s, outShift %d, %d golden sequences" %
              (out, len(blob), model["enc_shift"], model["gshift"], model["out_shift"],
               len(sample_cases(seed + 17))))
        return 0
    if mode == "--inspect":
        blob = open(argv[2], "rb").read()
        m = from_bytes(blob)
        print("W3GR valid: %d bytes, encShift %d, gateShift %s, outShift %d, samples %d" %
              (len(blob), m["enc_shift"], m["gshift"], m["out_shift"], m["train_samples"]))
        return 0
    if mode == "--golden":
        m = from_bytes(open(argv[2], "rb").read())
        print(golden_text(m, sample_cases(23)))
        return 0
    print("unknown mode")
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
