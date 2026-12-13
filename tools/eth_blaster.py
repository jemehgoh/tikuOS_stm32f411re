#!/usr/bin/env python3
"""UDP blaster for the STM32N6 Ethernet echo test (eth_udp_plan.md, E4).

Sends numbered datagrams to an echo port, collects the echoes and reports
rate, loss, reordering and round-trip time.  Every datagram starts with the
plan's 16-byte header:

    msg_id   u32  one value per run
    seq      u32  0, 1, 2, ...
    chunk    u16  chunk index (0: the blaster sends single-chunk messages)
    n_chunks u16  1
    t_origin u32  sender clock, microseconds, low 32 bits

then a counting-byte pattern up to the requested size.  The echo returns the
payload unchanged, so the receive side checks every byte.

Two modes:
  --window W   closed loop, W datagrams in flight; the result is the
               highest echo rate the device sustains without loss.
  --pps R      open loop, R datagrams per second for --seconds; the result
               shows where loss starts.

Examples:
    python tools/eth_blaster.py 169.254.85.20 --port 7 --size 64 --window 4
    python tools/eth_blaster.py 169.254.85.20 --port 7000 --size 1472 --pps 20000
    python tools/eth_blaster.py 169.254.85.20 --sweep
"""
import argparse
import select
import socket
import struct
import sys
import time

HDR = struct.Struct(">IIHHI")      # msg_id, seq, chunk, n_chunks, t_origin_us


def make_payload(msg_id, seq, size, t_us):
    head = HDR.pack(msg_id, seq, 0, 1, t_us & 0xFFFFFFFF)
    body = bytes((i & 0xFF) for i in range(size - HDR.size))
    return head + body


def percentile(sorted_vals, p):
    if not sorted_vals:
        return 0.0
    k = min(len(sorted_vals) - 1, int(round(p / 100.0 * (len(sorted_vals) - 1))))
    return sorted_vals[k]


def run(host, port, size, seconds, window=0, pps=0, msg_id=1, quiet=False):
    """Run one measurement and return a result dict."""
    size = max(size, HDR.size)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 * 1024 * 1024)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4 * 1024 * 1024)
    sock.connect((host, port))
    sock.setblocking(False)

    now_us = lambda: time.perf_counter_ns() // 1000
    sent_at = {}                  # seq -> perf_counter_ns at send
    rtts = []
    sent = recv = dup = bad = reordered = freed = 0
    highest = -1
    seen = set()
    next_seq = 0
    t_start = time.perf_counter()
    t_end = t_start + seconds
    interval = 1.0 / pps if pps else 0.0
    next_send = t_start
    idle_deadline = None

    def drain():
        nonlocal recv, dup, bad, reordered, highest
        while True:
            try:
                data = sock.recv(2048)
            except (BlockingIOError, ConnectionResetError):
                return
            t = time.perf_counter_ns()
            if len(data) < HDR.size:
                bad += 1
                continue
            mid, seq, _chunk, _n, _t0 = HDR.unpack_from(data)
            if mid != msg_id or seq not in sent_at and seq not in seen:
                bad += 1
                continue
            if len(data) != size or data[HDR.size:] != make_payload(
                    msg_id, seq, size, 0)[HDR.size:]:
                bad += 1
                continue
            if seq in seen:
                dup += 1
                continue
            seen.add(seq)
            recv += 1
            if seq < highest:
                reordered += 1
            highest = max(highest, seq)
            t_sent = sent_at.pop(seq, None)
            if t_sent is not None:
                rtts.append((t - t_sent) / 1000.0)

    while True:
        now = time.perf_counter()
        sending = now < t_end
        if sending:
            in_flight = sent - recv - freed
            can_send = (in_flight < window) if window else (now >= next_send)
            burst = 0
            while can_send and burst < 64:
                payload = make_payload(msg_id, next_seq, size, now_us())
                try:
                    sent_at[next_seq] = time.perf_counter_ns()
                    sock.send(payload)
                except (BlockingIOError, ConnectionRefusedError, OSError):
                    sent_at.pop(next_seq, None)
                    break
                sent += 1
                next_seq += 1
                burst += 1
                if window:
                    can_send = (sent - recv - freed) < window
                else:
                    next_send += interval
                    can_send = time.perf_counter() >= next_send
                    if next_send < time.perf_counter() - 0.05:
                        next_send = time.perf_counter()   # do not bank a backlog
        else:
            if idle_deadline is None:
                idle_deadline = now + 0.5     # let the last echoes arrive
            if now >= idle_deadline or not sent_at:
                break
        # a closed loop with a lost datagram would stall: free its slot
        if window and sending and sent - recv - freed >= window:
            oldest = min(sent_at.values()) if sent_at else None
            if oldest is not None and time.perf_counter_ns() - oldest > 200e6:
                for k in [k for k, v in sent_at.items() if v == oldest]:
                    sent_at.pop(k)
                    freed += 1         # slot reused; the datagram counts as lost
        select.select([sock], [], [], 0 if sending else 0.01)
        drain()

    elapsed = time.perf_counter() - t_start
    got = len(rtts)
    lost = sent - got - dup
    rtts.sort()
    res = {
        "port": port, "size": size, "mode": f"window={window}" if window else f"pps={pps}",
        "sent": sent, "echoed": got, "lost": max(lost, 0), "bad": bad, "dup": dup,
        "reordered": reordered, "seconds": elapsed,
        "tx_pps": sent / elapsed, "rx_pps": got / elapsed,
        "rx_mbps": got * (size + 28 + 18) * 8 / elapsed / 1e6,
        "rtt_min": rtts[0] if rtts else 0.0, "rtt_p50": percentile(rtts, 50),
        "rtt_p99": percentile(rtts, 99), "rtt_max": rtts[-1] if rtts else 0.0,
        "rtt_avg": sum(rtts) / len(rtts) if rtts else 0.0,
    }
    if not quiet:
        print_result(res)
    sock.close()
    return res


def print_result(r):
    print(f"port {r['port']:<5} size {r['size']:<5} {r['mode']:<12} "
          f"sent {r['sent']:<7} echoed {r['echoed']:<7} lost {r['lost']:<6} "
          f"bad {r['bad']} dup {r['dup']} reorder {r['reordered']} | "
          f"tx {r['tx_pps']:9.0f} pps  rx {r['rx_pps']:9.0f} pps "
          f"{r['rx_mbps']:7.1f} Mbit/s (wire) | rtt us min {r['rtt_min']:.0f} "
          f"avg {r['rtt_avg']:.0f} p50 {r['rtt_p50']:.0f} p99 {r['rtt_p99']:.0f} "
          f"max {r['rtt_max']:.0f}")
    sys.stdout.flush()


def sweep(host, seconds):
    msg = 100
    for port in (7, 7000):
        for size in (64, 512, 1472):
            print(f"-- port {port}, payload {size} bytes")
            msg += 1
            run(host, port, size, seconds, window=1, msg_id=msg)    # latency
            msg += 1
            run(host, port, size, seconds, window=8, msg_id=msg)    # max rate
            for pps in (2000, 10000, 30000):
                msg += 1
                run(host, port, size, seconds, pps=pps, msg_id=msg)


def e5_runs(host, seconds):
    """Latency runs for the timestamp test: one datagram in flight at a time."""
    msg = 200
    for port in (7, 7000):
        for size in (64, 512, 1472):
            msg += 1
            run(host, port, size, seconds, window=1, msg_id=msg)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("host")
    ap.add_argument("--port", type=int, default=7)
    ap.add_argument("--size", type=int, default=64, help="UDP payload bytes (16..1472)")
    ap.add_argument("--seconds", type=float, default=3.0)
    ap.add_argument("--window", type=int, default=0, help="closed loop, datagrams in flight")
    ap.add_argument("--pps", type=int, default=0, help="open loop, datagrams per second")
    ap.add_argument("--sweep", action="store_true", help="run the standard sweep")
    ap.add_argument("--e5", action="store_true",
                    help="run the latency runs the timestamp test logs (msg_id 201..206)")
    a = ap.parse_args()
    if a.sweep:
        sweep(a.host, a.seconds)
        return
    if a.e5:
        e5_runs(a.host, a.seconds)
        return
    if bool(a.window) == bool(a.pps):
        ap.error("give exactly one of --window and --pps")
    run(a.host, a.port, a.size, a.seconds, window=a.window, pps=a.pps)


if __name__ == "__main__":
    main()
