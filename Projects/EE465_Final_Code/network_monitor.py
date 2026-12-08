#!/usr/bin/env python3
"""EE465: monitor plaintext Sonoma HTTP requests and source MAC frame counts."""

import argparse
from collections import Counter
import csv
from datetime import datetime
from pathlib import Path
import shutil
import socket
import subprocess
import sys


DOMAINS = {"sonoma.edu", "www.sonoma.edu"}
FIELDS = [
    "frame.time_epoch", "eth.src", "ip.src", "ipv6.src",
    "http.request", "http.host",
]
CSV_COLUMNS = [
    "timestamp", "client_ip", "client_mac", "requested_domain",
    "http_request_count", "client_mac_frame_count",
]


class TrafficMonitor:
    """Keep counters local to this program and this capture session."""

    def __init__(self):
        self.frames = Counter()
        self.http_count = 0

    def process(self, line):
        # TShark supplies one tab-separated line for every captured frame.
        values = line.rstrip("\r\n").split("\t")
        if len(values) != len(FIELDS):
            raise ValueError("Unexpected TShark output: expected six fields.")
        epoch, mac, ipv4, ipv6, request, hosts = values
        mac = mac.split("|")[0].lower()
        if not mac:
            return []

        # Count ALL frames from this MAC, including ARP, DNS and HTTPS.
        self.frames[mac] += 1
        # TShark versions may export a Boolean as True or as 1.
        if not any(flag.strip().lower() in ("1", "true") for flag in request.split("|")):
            return []

        entries = []
        for host in hosts.split("|"):
            # Accept uppercase names, an optional port and a final DNS dot.
            domain = host.strip().lower().split(":", 1)[0].rstrip(".")
            if domain not in DOMAINS:
                continue

            # Multiple HTTP requests can be carried in a single frame.
            self.http_count += 1
            timestamp = datetime.fromtimestamp(float(epoch)).astimezone()
            entries.append({
                "timestamp": timestamp.isoformat(timespec="milliseconds"),
                "client_ip": (ipv4 or ipv6).split("|")[0],
                "client_mac": mac,
                "requested_domain": domain,
                "http_request_count": self.http_count,
                "client_mac_frame_count": self.frames[mac],
            })
        return entries


def make_command(args):
    command = ["tshark", "-l", "-n"]
    if args.read:
        command += ["-r", str(args.read)]
    else:
        # Keep decoded fields, but suppress live packet-count progress messages.
        command += ["-i", args.interface, "-s", "0", "-Q", "-P"]

    # Reassemble HTTP headers split across TCP segments.
    command += [
        "-o", "tcp.desegment_tcp_streams:TRUE",
        "-o", "http.desegment_headers:TRUE",
        "-T", "fields", "-E", "separator=/t",
        "-E", "occurrence=a", "-E", "aggregator=|",
    ]
    for field in FIELDS:
        command += ["-e", field]
    # No capture/display filter: MAC totals must include non-HTTP frames.
    return command


def display(entry):
    colored = sys.stdout.isatty()

    def color(text, code):
        return f"\033[{code}m{text}\033[0m" if colored else str(text)

    lines = [
        color(f"\n[HTTP REQUEST DETECTED #{entry['http_request_count']}]", "32"),
        color(entry["timestamp"], "90"),
        color(f"Client IP: {entry['client_ip']}", "33"),
        color(f"Client MAC: {entry['client_mac']}", "36"),
        f"Host: {entry['requested_domain']}",
        color(f"HTTP count: {entry['http_request_count']}", "32"),
        color(f"MAC frame count: {entry['client_mac_frame_count']}", "35"),
    ]
    print("\n".join(lines), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-i", "--interface", default="eth0")
    parser.add_argument("-r", "--read", type=Path, help="Read an existing pcap/pcapng")
    parser.add_argument("--label", default=socket.gethostname())
    parser.add_argument("--log", type=Path, help="New CSV filename; must not exist")
    args = parser.parse_args()
    if not shutil.which("tshark"):
        parser.error("TShark is missing. Install it with: sudo apt install tshark")

    # A separate log keeps each session's zero-based counters unambiguous.
    log_path = args.log or Path(
        f"network_log_{datetime.now():%Y%m%d_%H%M%S_%f}.csv"
    )
    monitor = TrafficMonitor()
    process = None
    stopped = False
    status = 0
    try:
        with log_path.open("x", newline="", encoding="utf-8") as log:
            writer = csv.DictWriter(log, fieldnames=CSV_COLUMNS)
            writer.writeheader()
            log.flush()
            source = args.read if args.read else args.interface
            print(f"Network Monitor - {args.label}", flush=True)
            print(f"Source: {source} | CSV: {log_path.resolve()}", flush=True)
            print("Counters start at zero. Press Ctrl+C to stop.", flush=True)
            process = subprocess.Popen(
                make_command(args), stdout=subprocess.PIPE,
                text=True, encoding="utf-8", bufsize=1,
            )
            try:
                for line in process.stdout:
                    for entry in monitor.process(line):
                        writer.writerow(entry)
                        log.flush()
                        display(entry)
                status = process.wait()
            except KeyboardInterrupt:
                stopped = True
    except (OSError, ValueError) as error:
        print(f"Error: {error}", file=sys.stderr)
        status = 1
    finally:
        if process is not None:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
            process.stdout.close()

    print(f"\nMatching HTTP requests: {monitor.http_count}")
    for mac, count in sorted(monitor.frames.items()):
        print(f"Frames from {mac}: {count}")
    if status and not stopped:
        print("Capture failed; check the TShark error above.", file=sys.stderr)
    return 0 if stopped else status


if __name__ == "__main__":
    raise SystemExit(main())
