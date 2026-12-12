#!/usr/bin/env python3
"""
edge_coco_check.py - offline check of the edge-detect app's M5 decoder
(st_yolodv2milli_actrelu_pt_coco_192, one int8 output [1,756,85]).

Reads a UART log of an EDGE_DUMP_RAW=1 build. Each dumped cycle carries
    DUMP_BEGIN cycle=N
    DO0:<hex offset>:<hex bytes>    raw output tensor, 64,260 bytes, cell-major
    DI:<hex offset>:<hex bytes>     Pipe1 RGB888 frame the NPU input came from
    DDET:cls:score*65536:x1*16:y1*16:x2*16:y2*16   detections the device computed
    DUMP_QUANT scale_n=.. zp=..     (scale in 1e-9)
    DUMP_END cycle=N
For each cycle it
  1. saves <out-dir>/<name>_c<N>.npz (out, img, ddet, scale, zp),
  2. decodes the raw tensor with the reference decoder (below),
  3. compares the device detections with it (count, class, 1 px, 0.01 score),
  4. draws the reference boxes on the dumped frame (<name>_c<N>.png, 3x).
Optional --onnx MODEL runs the ONNX model (needs onnxruntime) on the dumped
frame and compares its output bytes with the device tensor.

Reference decoder: decode_flat_grid and the per-class NMS of
Downloads/work/scripts/validation/postprocess_and_evaluate.py (validated
against COCO ground truth for this model, decode_config.yaml: strides
8/16/32, NMS IoU 0.65), with the two device-side steps the C decoder adds:
boxes clipped to 0..192 before NMS, boxes under 1 px dropped, and at most
128 candidates (best score first) entering NMS.

Usage:
    python tools/npu/edge_coco_check.py LOG [--out-dir DIR] [--name NAME]
        [--score-thr 0.4] [--iou 0.65] [--swap-rb] [--onnx MODEL]
    python tools/npu/edge_coco_check.py --selftest

Exit status 0 when every dumped cycle matches, 1 otherwise.

SPDX-License-Identifier: Apache-2.0
"""
import argparse
import os
import re
import sys

import numpy as np

R = 192
ROWS, COLS = 756, 85
STRIDES = (8, 16, 32)
MAX_CAND = 128
MAX_OUT = 16

COCO80 = (
    "person bicycle car motorcycle airplane bus train truck boat "
    "traffic_light fire_hydrant stop_sign parking_meter bench bird cat dog "
    "horse sheep cow elephant bear zebra giraffe backpack umbrella handbag tie "
    "suitcase frisbee skis snowboard sports_ball kite baseball_bat "
    "baseball_glove skateboard surfboard tennis_racket bottle wine_glass cup "
    "fork knife spoon bowl banana apple sandwich orange broccoli carrot "
    "hot_dog pizza donut cake chair couch potted_plant bed dining_table "
    "toilet tv laptop mouse remote keyboard cell_phone microwave oven toaster "
    "sink refrigerator book clock vase scissors teddy_bear hair_drier "
    "toothbrush").split()
assert len(COCO80) == 80


# ---------------------------------------------------------------- reference
def decode_flat_grid(a):
    """a: float [756, 85] (dequantised). Returns boxes xyxy [756, 4]."""
    boxes, i0 = [], 0
    for s in STRIDES:
        g = R // s
        gy, gx = np.meshgrid(np.arange(g), np.arange(g), indexing="ij")
        p = a[i0:i0 + g * g]
        cx = (gx.reshape(-1) + p[:, 0]) * s
        cy = (gy.reshape(-1) + p[:, 1]) * s
        w = np.exp(np.clip(p[:, 2], -10, 10)) * s
        h = np.exp(np.clip(p[:, 3], -10, 10)) * s
        boxes.append(np.stack([cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2], 1))
        i0 += g * g
    assert i0 == len(a)
    return np.concatenate(boxes)


def iou(a, b):
    ix = max(0.0, min(a[2], b[2]) - max(a[0], b[0]))
    iy = max(0.0, min(a[3], b[3]) - max(a[1], b[1]))
    inter = ix * iy
    if inter <= 0:
        return 0.0
    u = (a[2] - a[0]) * (a[3] - a[1]) + (b[2] - b[0]) * (b[3] - b[1]) - inter
    return inter / u if u > 0 else 0.0


def reference(out_q, scale, zp, score_thr, iou_thr):
    """out_q: int8 [756, 85]. Returns list of (cls, score, x1, y1, x2, y2)."""
    a = (out_q.astype(np.float32) - zp) * np.float32(scale)
    box = np.clip(decode_flat_grid(a), 0, R)
    sc = a[:, 5:] * a[:, 4:5]
    cls = sc.argmax(1)
    score = sc[np.arange(ROWS), cls]
    ok = (score > score_thr) & (box[:, 2] - box[:, 0] >= 1) & (box[:, 3] - box[:, 1] >= 1)
    idx = np.nonzero(ok)[0]
    idx = idx[np.argsort(-score[idx], kind="stable")][:MAX_CAND]
    kept = []
    for i in idx:
        if len(kept) >= MAX_OUT:
            break
        if all(c != cls[i] or iou(box[i], box[k]) <= iou_thr for k, c in
               ((k, cls[k]) for k in kept)):
            kept.append(i)
    return [(int(cls[i]), float(score[i]), *map(float, box[i])) for i in kept]


# ---------------------------------------------------------------- log parse
def parse_log(path):
    cycles, cur = [], None
    rx_hex = re.compile(r"^D(O0|I):([0-9a-fA-F]+):([0-9a-fA-F]*)$")
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            m = re.match(r"^DUMP_BEGIN cycle=(\d+)", line)
            if m:
                cur = dict(cycle=int(m.group(1)), O0=bytearray(ROWS * COLS),
                           I=bytearray(R * R * 3), seen={"O0": 0, "I": 0},
                           ddet=[], scale=None, zp=None, bad=0)
                continue
            if cur is None:
                continue
            m = rx_hex.match(line)
            if m:
                try:
                    hx = bytes.fromhex(m.group(3))
                except ValueError:          # truncated line (odd hex count)
                    cur["bad"] += 1
                    continue
                tag, off = m.group(1), int(m.group(2), 16)
                cur[tag][off:off + len(hx)] = hx
                cur["seen"][tag] += len(hx)
                continue
            if line.startswith("DDET:"):
                v = [int(x) for x in line[5:].split(":")]
                cur["ddet"].append((v[0], v[1] / 65536.0, *(x / 16.0 for x in v[2:6])))
                continue
            m = re.match(r"^DUMP_QUANT scale_n=(-?\d+) zp=(-?\d+)", line)
            if m:
                cur["scale"], cur["zp"] = int(m.group(1)) * 1e-9, int(m.group(2))
                continue
            if line.startswith("DUMP_END"):
                cycles.append(cur)
                cur = None
    return cycles


# ---------------------------------------------------------------- compare
def compare(dev, ref, px_tol=1.0, score_tol=0.01):
    if len(dev) != len(ref):
        return False, f"count device={len(dev)} reference={len(ref)}"
    for k, (d, r) in enumerate(zip(dev, ref)):
        if d[0] != r[0]:
            return False, f"det {k}: class device={d[0]} reference={r[0]}"
        if abs(d[1] - r[1]) > score_tol:
            return False, f"det {k}: score device={d[1]:.3f} reference={r[1]:.3f}"
        if max(abs(x - y) for x, y in zip(d[2:], r[2:])) > px_tol:
            return False, f"det {k}: box device={d[2:]} reference={r[2:]}"
    return True, "match"


def fmt(dets):
    return "\n".join(f"    {COCO80[c]}({c}) score={s:.3f} box192=[{x1:.1f},{y1:.1f},{x2:.1f},{y2:.1f}]"
                     for c, s, x1, y1, x2, y2 in dets) or "    (none)"


def draw(img_rgb, dets, path):
    import cv2
    im = cv2.resize(np.ascontiguousarray(img_rgb[:, :, ::-1]), (R * 3, R * 3),
                    interpolation=cv2.INTER_NEAREST)
    for c, s, x1, y1, x2, y2 in dets:
        p1, p2 = (int(x1 * 3), int(y1 * 3)), (int(x2 * 3), int(y2 * 3))
        cv2.rectangle(im, p1, p2, (0, 0, 255), 2)
        cv2.putText(im, f"{COCO80[c]} {s:.2f}", (p1[0] + 3, max(p1[1] + 14, 14)),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.5, (0, 255, 255), 1, cv2.LINE_AA)
    cv2.imwrite(path, im)


def onnx_check(model, img_rgb, swap_rb, out_q, scale, zp):
    import onnxruntime as ort
    sess = ort.InferenceSession(model, providers=["CPUExecutionProvider"])
    x = img_rgb[:, :, ::-1] if swap_rb else img_rgb
    x = x.transpose(2, 0, 1)[None].astype(np.float32)
    y = sess.run(None, {sess.get_inputs()[0].name: x})[0].reshape(ROWS, COLS)
    yq = np.clip(np.round(y / scale) + zp, -128, 127).astype(np.int16)
    d = np.abs(yq - out_q.astype(np.int16))
    return (f"onnx vs device: |dq| max={d.max()} mean={d.mean():.3f} "
            f"<=1: {100.0 * (d <= 1).mean():.1f}% <=2: {100.0 * (d <= 2).mean():.1f}%")


# ---------------------------------------------------------------- selftest
def selftest():
    """Synthetic tensor: two objects of class 0 on adjacent cells (one must be
    suppressed), one of class 41 overlapping them (must survive), one below
    threshold. Checks the reference itself, the format round trip and compare."""
    scale, zp = 0.0540515, 19
    q = np.full((ROWS, COLS), zp, np.int8)          # everything 0 -> no detections

    def put(row, tx, ty, tw, th, obj, cls, p):
        q[row, :5] = np.clip(np.round(np.array([tx, ty, tw, th, obj]) / scale) + zp, -128, 127)
        q[row, 5 + cls] = np.clip(round(p / scale) + zp, -128, 127)

    put(10 * 24 + 10, 0.5, 0.5, 2.0, 2.5, 0.92, 0, 0.92)     # person at (84,84)
    put(10 * 24 + 11, 0.4, 0.5, 2.0, 2.5, 0.75, 0, 0.86)     # duplicate, suppressed
    put(576 + 5 * 12 + 5, 0.5, 0.5, 1.0, 1.0, 0.86, 41, 0.86)  # cup at (88,88)
    put(720 + 0, 0.5, 0.5, 0.0, 0.0, 0.3, 2, 0.9)            # below threshold
    ref = reference(q, scale, zp, 0.4, 0.65)
    assert [d[0] for d in ref] == [0, 41], ref
    c, s, x1, y1, x2, y2 = ref[0]
    w = np.exp(np.float32((round(2.0 / scale)) * scale)) * 8
    assert abs((x1 + x2) / 2 - 84.0) < 0.3 and abs((x2 - x1) - w) < 0.5, ref[0]
    dev = [(d[0], round(d[1] * 65536) / 65536, *(round(v * 16) / 16 for v in d[2:])) for d in ref]
    ok, why = compare(dev, ref)
    assert ok, why
    assert not compare(dev[:1], ref)[0]
    assert reference(np.full((ROWS, COLS), zp, np.int8), scale, zp, 0.4, 0.65) == []
    print("selftest ok:\n" + fmt(ref))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    ap.add_argument("log", nargs="?")
    ap.add_argument("--out-dir", default="tests/npu/fixtures/coco192")
    ap.add_argument("--name", default=None)
    ap.add_argument("--score-thr", type=float, default=0.40)
    ap.add_argument("--iou", type=float, default=0.65)
    ap.add_argument("--swap-rb", action="store_true",
                    help="the build used EDGE_NN_SWAP_RB=1 (for --onnx)")
    ap.add_argument("--onnx", default=None)
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    if not a.log:
        ap.error("LOG is required")
    name = a.name or os.path.splitext(os.path.basename(a.log))[0]
    cycles = parse_log(a.log)
    if not cycles:
        print("no DUMP_BEGIN..DUMP_END block in the log")
        return 1
    os.makedirs(a.out_dir, exist_ok=True)
    all_ok = True
    for c in cycles:
        n = c["cycle"]
        complete = (c["seen"]["O0"] == ROWS * COLS and c["seen"]["I"] == R * R * 3
                    and c["bad"] == 0 and c["scale"] is not None)
        if c["bad"] or c["scale"] is None:
            print(f"cycle {n}: {c['bad']} malformed hex lines, "
                  f"scale line {'missing (default used)' if c['scale'] is None else 'ok'}")
        scale = c["scale"] if c["scale"] else 0.0540515147
        zp = c["zp"] if c["zp"] is not None else 19
        out_q = np.frombuffer(bytes(c["O0"]), np.int8).reshape(ROWS, COLS)
        img = np.frombuffer(bytes(c["I"]), np.uint8).reshape(R, R, 3)
        base = os.path.join(a.out_dir, f"{name}_c{n}")
        np.savez_compressed(base + ".npz", out=out_q, img=img,
                            ddet=np.array(c["ddet"], np.float64).reshape(-1, 6),
                            scale=scale, zp=zp)
        ref = reference(out_q, scale, zp, a.score_thr, a.iou)
        ok, why = compare(c["ddet"], ref)
        ok = ok and complete
        all_ok &= ok
        best_obj = (int(out_q[:, 4].max()) - zp) * scale
        print(f"cycle {n}: {'PASS' if ok else 'FAIL'} ({why}"
              f"{'' if complete else ', dump incomplete: O0 %d I %d bytes' % (c['seen']['O0'], c['seen']['I'])})"
              f" scale={scale:.7f} zp={zp} best_obj={best_obj:.3f}")
        print("  device:\n" + fmt(c["ddet"]))
        print("  reference:\n" + fmt(ref))
        draw(img, ref, base + ".png")
        print(f"  saved {base}.npz, {base}.png")
        if a.onnx:
            print("  " + onnx_check(a.onnx, img, a.swap_rb, out_q, scale, zp))
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
