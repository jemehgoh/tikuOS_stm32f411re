#!/usr/bin/env python3
"""Stand-in for the laptop "cloud" server of the escalation path (eth_udp_plan.md, E6).

Receives chunked messages from the N6 over UDP (the format of
tikukits/net/chunk/tiku_kits_net_chunk.h), reassembles them and answers each
complete message with a reply message of the same format: status 0, the
received length, the CRC-32 of the message and three fixed boxes.  The N6
checks all three, so a passing run proves the chunks arrived whole.

Behaviour per message is picked by the top byte of msg_id so one run can test
every case:
    0x00  answer at once                      (plus --delay-ms, a stand-in for
                                               the big model's inference time)
    0x01  drop chunk 1 of the first send      (the N6 must resend)
    0x02  answer 400 ms late                  (the N6 must give up, then ignore
                                               the late reply)
    0x03  pad the reply to 3016 bytes         (a multi-chunk reply)

The server also sends the N6 a short "hello" datagram every half second from
its own port.  On Windows that outbound datagram is what lets the N6's
datagrams back in through the firewall, since they travel the reverse of the
same address and port pair.

Run:  python tools/eth_cloud_stub.py --n6 169.254.85.20
"""
import argparse
import heapq
import select
import socket
import struct
import time
import zlib

HDR = struct.Struct(">IIHHI")           # msg_id, seq, chunk_idx, n_chunks, t_origin_us
CHUNK_DATA = 1456
BOXES = b"".join(struct.pack(">fffff", *b) for b in (
    (0.9, 10.0, 20.0, 110.0, 220.0),
    (0.7, 300.0, 40.0, 380.0, 190.0),
    (0.6, 50.0, 260.0, 160.0, 330.0)))


def chunk_message(msg_id, payload, seq0, t_origin):
    n = max(1, -(-len(payload) // CHUNK_DATA))
    out = []
    for i in range(n):
        data = payload[i * CHUNK_DATA:(i + 1) * CHUNK_DATA]
        out.append(HDR.pack(msg_id, seq0 + i, i, n, t_origin) + data)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("--n6", default="169.254.85.20", help="the N6's address")
    ap.add_argument("--n6-port", type=int, default=9100)
    ap.add_argument("--port", type=int, default=9000)
    ap.add_argument("--delay-ms", type=float, default=0.0,
                    help="wait this long before each reply (scenario 0x00)")
    ap.add_argument("--seconds", type=float, default=0, help="stop after this long (0: run until Ctrl-C)")
    a = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 * 1024 * 1024)
    sock.bind(("0.0.0.0", a.port))
    sock.setblocking(False)
    n6 = (a.n6, a.n6_port)

    msgs = {}            # msg_id -> dict(chunks, n, first, last, dups, dropped)
    done = set()
    sched = []           # heap of (when, tiebreak, datagram, addr)
    tie = 0
    seq = 0
    next_hello = 0.0
    t_end = time.time() + a.seconds if a.seconds else None
    print(f"listening on {a.port}, hello to {a.n6}:{a.n6_port}", flush=True)

    while t_end is None or time.time() < t_end:
        now = time.time()
        if now >= next_hello:
            try:
                sock.sendto(b"hello", n6)
            except OSError:
                pass                      # the N6 is not up yet
            next_hello = now + 0.5
        while sched and sched[0][0] <= now:
            _, _, dgram, addr = heapq.heappop(sched)
            sock.sendto(dgram, addr)
        timeout = 0.05
        if sched:
            timeout = max(0.0, min(timeout, sched[0][0] - now))
        r, _, _ = select.select([sock], [], [], timeout)
        if not r:
            continue
        while True:
            try:
                data, addr = sock.recvfrom(2048)
            except (BlockingIOError, ConnectionResetError):
                break
            t = time.time()
            if len(data) < HDR.size:
                continue
            msg_id, dseq, idx, n, t_origin = HDR.unpack_from(data)
            m = msgs.setdefault(msg_id, dict(chunks={}, n=n, first=t, last=t,
                                             dups=0, dropped=False, sends=0,
                                             addr=addr))
            if msg_id >> 24 == 0x01 and idx == 1 and not m["dropped"]:
                m["dropped"] = True
                print(f"msg {msg_id:#010x}: dropping chunk 1 of the first send", flush=True)
                continue
            if idx in m["chunks"]:
                m["dups"] += 1
            m["chunks"][idx] = data[HDR.size:]
            m["last"] = t
            if len(m["chunks"]) == n:
                payload = b"".join(m["chunks"][i] for i in range(n))
                crc = zlib.crc32(payload) & 0xFFFFFFFF
                reply = struct.pack(">IIII", 0, len(payload), crc, 3) + BOXES
                scenario = msg_id >> 24
                if scenario == 3:
                    reply += bytes(3016 - len(reply))
                delay = {0: a.delay_ms / 1000.0, 2: 0.4}.get(scenario, 0.0)
                grams = chunk_message(msg_id, reply, seq, int(t * 1e6) & 0xFFFFFFFF)
                seq += len(grams)
                for g in grams:
                    tie += 1
                    heapq.heappush(sched, (time.time() + delay, tie, g, m["addr"]))
                span = (m["last"] - m["first"]) * 1e3
                print(f"msg {msg_id:#010x}: {len(payload):7d} bytes in {n:3d} chunks, "
                      f"{m['dups']} duplicates, first-to-last chunk {span:7.2f} ms, "
                      f"crc {crc:08x}, reply {len(reply)} bytes in {len(grams)} chunks"
                      f"{f', delayed {delay * 1e3:.0f} ms' if delay else ''}", flush=True)
                done.add(msg_id)
                m["chunks"] = {}          # a resend would be answered again
    print(f"{len(done)} messages completed")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
