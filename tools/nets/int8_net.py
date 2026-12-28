#!/usr/bin/env python3
"""Converts an int16 K32H3 .nnue net into an IFN8 net: int8 feature-transformer rows (weight = code * step),
coded to compress well (the web net; docs/findings.md, "The network"). No training: the layer stacks and
the FT biases are copied, only the FT weights are quantised.

  tools/nets/int8_net.py nets/ifn-05.nnue out.nnue [--step 3] [--br out.nnue.br [--json net.json --name N]]
                         [--dequant out16.nnue]

--br also writes the file compressed with brotli -q 11 -w 24 (the `brotli` CLI; a standard window, so any
brotli decoder reads it); --json writes the web build's net.json for it (name, file, bytes, sha256).
--dequant writes the same weights as an int16 .nnue (code * step): it evaluates
exactly like the IFN8 net, which checks the engine's int8 path against its int16 path.

Format (read by NNUE::loadBuffer, src/nnue/load.cpp): "IFN8", u32 version 1, u32 L1, u32 step, int16 FT
biases[L1], a live-row bitmap (one bit per FT row, LSB first), then L1 bytes per live row in the order
regime, piece-square, king rank, king file: the zigzag-coded residual (mod 256) of each code against the
prediction (W + N + 1) >> 1 from the same feature in the neighbouring king buckets (W = file - 1,
N = rank - 1 on the 8 x 4 grid; a missing neighbour is replaced by the other, both missing by 0), then the
layer stacks as in the .nnue file.

Rows of features that never occur are dropped (zero): pawns on the first and last rank, rooks and queens
in regime 0 (no rook or queen on the board), the enemy queen in regime 1 (none for the enemy), any non-king
piece on the own king's square. Never read by the engine: zeroing them in the int16 net leaves the eval of
20k game positions and the bench unchanged.

Quantisation: nearest code, ties (even steps only: the weights are integers) to the even code, clipped
to +-127.
"""
import argparse, hashlib, json, os, subprocess, sys

import numpy as np

KING_BUCKETS, REGIMES, PLANES = 32, 3, 704
INPUTS = KING_BUCKETS * REGIMES * PLANES


def dead_rows():
    """Rows (regime, king bucket, plane) of features that never occur, as a flat mask over the FT rows."""
    m = np.zeros((REGIMES, KING_BUCKETS, 11, 64), bool)
    sq = np.arange(64)
    m[:, :, 0:2, (sq >> 3 == 0) | (sq >> 3 == 7)] = True  # pawns on the first / last rank
    m[0, :, 6:10, :] = True                                # regime 0: no rooks, no queens
    m[1, :, 9, :] = True                                   # regime 1: no enemy queen
    for kb in range(KING_BUCKETS):                         # own king square: rank kb / 4, file 4 + kb % 4
        m[:, kb, 0:10, (kb // 4) * 8 + 4 + kb % 4] = True
    return m.reshape(INPUTS)


def quantise(w, step):
    lo = np.floor_divide(w, step)
    r = w - lo * step                                     # w = lo * step + r, 0 <= r < step
    q = lo + (2 * r > step)
    if step % 2 == 0:
        q = np.where(2 * r == step, lo + (lo & 1), q)     # ties to even
    return np.clip(q, -127, 127)


def residuals(q, live):
    """Zigzag residuals of the live rows, in file order (regime, plane, rank, file)."""
    g = q.reshape(REGIMES, 8, 4, PLANES, -1)
    z = np.zeros_like(g)
    north = np.concatenate([z[:, :1], g[:, :-1]], 1)
    west = np.concatenate([z[:, :, :1], g[:, :, :-1]], 2)
    file0 = (np.arange(4) == 0)[None, None, :, None, None]
    rank0 = (np.arange(8) == 0)[None, :, None, None, None]
    w = np.where(file0, north, west)
    n = np.where(rank0, w, north)
    res = g - ((w + n + 1) >> 1)
    res = ((res + 128) & 255) - 128
    zz = ((res << 1) ^ (res >> 31)).astype(np.uint8)
    order = zz.transpose(0, 3, 1, 2, 4)                   # regime, plane, rank, file, neuron
    return order[live.reshape(REGIMES, 8, 4, PLANES).transpose(0, 3, 1, 2)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("src"); ap.add_argument("out")
    ap.add_argument("--step", type=int, default=3)
    ap.add_argument("--br", help="also write the brotli-compressed file here")
    ap.add_argument("--json", help="with --br: write net.json for the compressed file here")
    ap.add_argument("--name", help="the net's name in net.json")
    ap.add_argument("--dequant", help="also write the int16 equivalent (.nnue) here")
    a = ap.parse_args()

    raw = np.fromfile(a.src, np.uint8)
    l1, rest = divmod(raw.size - 77952, 136194)
    if rest or l1 <= 0:
        sys.exit(f"{a.src}: {raw.size} bytes is not a K32H3 .nnue net")
    if not 1 <= a.step <= 258:
        sys.exit("--step must be 1..258 (127 * step must fit int16)")
    nb, nw = 2 * l1, 2 * INPUTS * l1
    bias = raw[:nb]
    w = raw[nb:nb + nw].view(np.int16).reshape(INPUTS, l1).astype(np.int32)
    stacks = raw[nb + nw:]

    dead = dead_rows()
    q = quantise(w, a.step)
    q[dead] = 0
    live = np.abs(q).max(1) > 0                           # also drops live rows that quantise to zero
    clipped = int((np.abs(w[~dead]) > 127 * a.step + a.step // 2).sum())

    header = np.array([1, l1, a.step], np.uint32)
    with open(a.out, "wb") as f:
        f.write(b"IFN8"); f.write(header.tobytes()); f.write(bias.tobytes())
        f.write(np.packbits(live, bitorder="little").tobytes())
        f.write(residuals(q, live).tobytes())
        f.write(stacks.tobytes())
    size = os.path.getsize(a.out)
    print(f"{a.out}: L1 {l1}, step {a.step}, {int(live.sum())} of {INPUTS} rows stored, "
          f"{clipped} weights clipped, {size} bytes")

    if a.dequant:
        with open(a.dequant, "wb") as f:
            f.write(bias.tobytes()); f.write((q * a.step).astype(np.int16).tobytes()); f.write(stacks.tobytes())
        print(f"{a.dequant}: int16 equivalent")
    if a.br:
        subprocess.run(["brotli", "-q", "11", "-w", "24", "-f", "-o", a.br, a.out], check=True)
        data = open(a.br, "rb").read()
        sha = hashlib.sha256(data).hexdigest()
        print(f"{a.br}: {len(data)} bytes ({len(data) / 2**20:.2f} MiB), sha256 {sha}")
        if a.json:
            with open(a.json, "w") as f:
                json.dump({"name": a.name or os.path.basename(a.out), "file": os.path.basename(a.br),
                           "bytes": len(data), "sha256": sha}, f)
                f.write("\n")


if __name__ == "__main__":
    main()
