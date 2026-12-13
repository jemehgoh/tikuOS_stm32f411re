#!/usr/bin/env python3
"""Join the N6 timestamp log with a capture of the same run (eth_udp_plan.md, E5).

Inputs
    --uart FILE   the N6 test's console output: R,... records and CLK,... pairs
    --pcap FILE   a capture of the echo traffic taken on the host's adapter
Records and packets are matched on (msg_id, seq): the first eight bytes of the
UDP payload, which the echo returns unchanged.

What it reports, per port and payload size
    dwt_done   N6 turnaround by the cycle counter: tx_done - rx_seen
    dwt_desc   the same to the moment the descriptor was handed to the DMA
    hw         N6 turnaround by the MAC clock: hw_tx - hw_rx (start of the
               received frame to start of the sent frame)
    hw-dwt     what the two disagree by; for a store-and-forward receive it is
               about one frame time on the wire plus fixed latencies
    capture    request-to-reply time on the host's adapter capture
    residual   capture - hw: the time the cable, the adapter and the host's
               timestamping add to a round trip, which a Wi-Fi model must
               subtract before it inserts its own link time
and the ratio of the MAC clock to the cycle counter over the whole run.
"""
import argparse
import re
import subprocess
import sys
from collections import defaultdict

TSHARK = r"C:\Program Files\Wireshark\tshark.exe"


def parse_uart(path):
    recs, clk = [], {}
    for line in open(path, encoding="utf-8", errors="replace"):
        line = line.strip()
        if line.startswith("R,"):
            f = line.split(",")
            if len(f) != 14:
                continue
            try:
                (msg, seq, ln, cb, rx, app, txd, txdone,
                 rs, rns, ts, tns, valid) = (int(x) for x in f[1:])
            except ValueError:
                continue
            recs.append(dict(msg=msg, seq=seq, len=ln, cb=cb, rx=rx, app=app,
                             txd=txd, txdone=txdone,
                             hw_rx=rs * 10**9 + rns, hw_tx=ts * 10**9 + tns,
                             valid=valid))
        elif line.startswith("CLK,"):
            f = line.split(",")
            if len(f) == 5:
                clk[f[1]] = (int(f[2]), int(f[3]) * 10**9 + int(f[4]))
        elif "hz=" in line and "ts echo on" in line:
            m = re.search(r"hz=(\d+)", line)
            clk["hz"] = int(m.group(1))
    return recs, clk


def parse_pcap(path, n6_ip):
    out = subprocess.run(
        [TSHARK, "-r", path, "-Y", "udp", "-T", "fields", "-e", "frame.time_epoch",
         "-e", "ip.src", "-e", "ip.dst", "-e", "udp.dstport", "-e", "udp.srcport",
         "-e", "udp.payload"],
        capture_output=True, text=True, check=True).stdout
    req, rep = {}, {}
    for line in out.splitlines():
        f = line.split("\t")
        if len(f) != 6 or len(f[5].replace(":", "")) < 16:
            continue
        t = float(f[0])
        raw = bytes.fromhex(f[5].replace(":", ""))
        msg = int.from_bytes(raw[0:4], "big")
        seq = int.from_bytes(raw[4:8], "big")
        if f[2] == n6_ip:
            req.setdefault((msg, seq), t)
        elif f[1] == n6_ip:
            rep.setdefault((msg, seq), t)
    return req, rep


def stats(vals):
    if not vals:
        return "n=0"
    v = sorted(vals)
    n = len(v)
    return (f"n={n:<4} min {v[0]:8.2f}  p50 {v[n // 2]:8.2f}  "
            f"p99 {v[min(n - 1, int(n * 0.99))]:8.2f}  max {v[-1]:8.2f}")


def size_class(length):
    return 64 if length <= 200 else (512 if length <= 700 else 1472)


def fit(xs, ys):
    """Least-squares slope and intercept, and the rms residual."""
    n = len(xs)
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    sxy = sum((x - mx) * (y - my) for x, y in zip(xs, ys))
    a = sxy / sxx
    b = my - a * mx
    rms = (sum((y - (a * x + b)) ** 2 for x, y in zip(xs, ys)) / n) ** 0.5
    return a, b, rms


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("--uart", required=True)
    ap.add_argument("--pcap", required=True)
    ap.add_argument("--ip", default="169.254.85.20", help="the N6's address")
    a = ap.parse_args()

    recs, clk = parse_uart(a.uart)
    req, rep = parse_pcap(a.pcap, a.ip)
    hz = clk.get("hz", 150_000_000)
    if not recs:
        sys.exit("no R, records in the console output")
    print(f"{len(recs)} records, {len(req)} requests and {len(rep)} replies in the capture, "
          f"cycle counter {hz} Hz")

    # --- clock comparison ----------------------------------------------------
    if "start" in clk and "end" in clk:
        dc = clk["end"][0] - clk["start"][0]
        dm = clk["end"][1] - clk["start"][1]
        # readings are taken a few cycles apart, far below the 1e-6 shown
        ratio = (dm / 1e9) / (dc / hz)
        print(f"\nMAC clock vs cycle counter over {dc / hz:.1f} s: "
              f"MAC advanced {dm / 1e9:.6f} s, cycles {dc / hz:.6f} s, ratio {ratio:.8f}")
    both = [r for r in recs if r["valid"] & 1]
    if len(both) > 10:
        xs = [(r["rx"] - recs[0]["rx"]) / hz for r in both]
        ys = [(r["hw_rx"] - both[0]["hw_rx"]) / 1e9 for r in both]
        slope, icpt, rms = fit(xs, ys)
        print(f"per-packet fit hw_rx vs rx_seen: slope {slope:.8f} "
              f"({(slope - 1) * 1e6:+.1f} ppm), rms residual {rms * 1e6:.2f} us "
              f"(rx_seen trails the frame by a size-dependent delay)")

    # MAC clock against the capture host's clock: the request's capture time
    # against the MAC time the frame arrived.  Both are offset by constant
    # delays, so only the slope means anything.
    pairs = [((req[(r["msg"], r["seq"])]), r["hw_rx"] / 1e9) for r in recs
             if r["valid"] & 1 and (r["msg"], r["seq"]) in req]
    if len(pairs) > 20:
        t0, h0 = pairs[0]
        slope, icpt, rms = fit([p[0] - t0 for p in pairs], [p[1] - h0 for p in pairs])
        print(f"MAC clock vs capture host clock over {pairs[-1][0] - t0:.1f} s: "
              f"slope {slope:.8f} ({(slope - 1) * 1e6:+.1f} ppm), rms {rms * 1e6:.1f} us")
    # --- per class ----------------------------------------------------------
    groups = defaultdict(list)
    for r in recs:
        groups[(r["cb"], size_class(r["len"]))].append(r)
    print()
    for (cb, sz), rs in sorted(groups.items()):
        port = 7000 if cb else 7
        dwt_done = [(r["txdone"] - r["rx"]) / hz * 1e6 for r in rs]
        dwt_desc = [(r["txd"] - r["rx"]) / hz * 1e6 for r in rs]
        hw = [(r["hw_tx"] - r["hw_rx"]) / 1e3 for r in rs if r["valid"] == 3]
        diff = [(r["hw_tx"] - r["hw_rx"]) / 1e3 - (r["txdone"] - r["rx"]) / hz * 1e6
                for r in rs if r["valid"] == 3]
        cap, resid = [], []
        for r in rs:
            k = (r["msg"], r["seq"])
            if k in req and k in rep and r["valid"] == 3:
                c = (rep[k] - req[k]) * 1e6
                cap.append(c)
                resid.append(c - (r["hw_tx"] - r["hw_rx"]) / 1e3)
        print(f"port {port:<5} payload ~{sz:<5} records {len(rs)}")
        print(f"   dwt_done (us) {stats(dwt_done)}")
        print(f"   dwt_desc (us) {stats(dwt_desc)}")
        print(f"   hw       (us) {stats(hw)}")
        print(f"   hw-dwt   (us) {stats(diff)}")
        print(f"   capture  (us) {stats(cap)}")
        print(f"   residual (us) {stats(resid)}")
    miss = sum(1 for r in recs if r["valid"] != 3)
    print(f"\nrecords without both MAC stamps: {miss}")
    unmatched = sum(1 for r in recs if (r["msg"], r["seq"]) not in req
                    or (r["msg"], r["seq"]) not in rep)
    print(f"records not found in the capture (request and reply): {unmatched}")


if __name__ == "__main__":
    main()
