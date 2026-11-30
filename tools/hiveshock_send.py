#!/usr/bin/env python3
"""Talk to the game's HiveShock bridge without the HiveShock app (docs/HIVESHOCK.md).

Send one effect, exactly as HiveShock does (one connection, one JSON line):

    python3 tools/hiveshock_send.py damage 20 fulano
    python3 tools/hiveshock_send.py poison_lethal
    python3 tools/hiveshock_send.py message 2 fulano
    python3 tools/hiveshock_send.py shake --seconds 8

Watch the events the game reports (stand in for HiveShock's event server; close
HiveShock first, both want port 43002):

    python3 tools/hiveshock_send.py --listen

Options: --host (default 127.0.0.1), --port (43000), --event-port (43002).
"""
import argparse
import json
import socket
import sys


def send(host, port, action, value, user, seconds):
    cmd = {"action": action}
    if value is not None:
        cmd["value"] = value
    if seconds is not None:
        cmd["seconds"] = seconds
    if user:
        cmd["user"] = user
    line = json.dumps(cmd) + "\n"
    try:
        with socket.create_connection((host, port), timeout=3) as s:
            s.sendall(line.encode("utf-8"))
    except OSError as e:
        print(f"could not reach the game at {host}:{port}: {e}", file=sys.stderr)
        print("Is OPTIONS > HIVESHOCK set to ON?", file=sys.stderr)
        return 1
    print(f"sent {line.strip()}")
    return 0


def listen(port):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        srv.bind(("127.0.0.1", port))
    except OSError as e:
        print(f"cannot listen on 127.0.0.1:{port}: {e} (is HiveShock running?)", file=sys.stderr)
        return 1
    srv.listen(1)
    print(f"waiting for the game on 127.0.0.1:{port} (Ctrl+C to stop)")
    try:
        while True:
            conn, _ = srv.accept()
            print("game connected")
            with conn, conn.makefile("r", encoding="utf-8") as f:
                for line in f:
                    print("event:", line.strip())
            print("game disconnected")
    except KeyboardInterrupt:
        return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("action", nargs="?", help="effect id, e.g. heal, damage, poison, kill, shake, message")
    ap.add_argument("value", nargs="?", type=int, help="the effect's value (health, message index...)")
    ap.add_argument("user", nargs="?", default="TESTER", help="viewer name shown in the bubble")
    ap.add_argument("--seconds", type=int)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=43000)
    ap.add_argument("--event-port", type=int, default=43002)
    ap.add_argument("--listen", action="store_true", help="print the game's events")
    args = ap.parse_args()

    if args.listen:
        return listen(args.event_port)
    if not args.action:
        ap.print_help()
        return 2
    return send(args.host, args.port, args.action, args.value, args.user, args.seconds)


if __name__ == "__main__":
    sys.exit(main())
