#!/usr/bin/env python3
"""Start the Octa developer platform web UI on localhost."""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from app import create_app  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description="Octa developer platform")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8642)
    ap.add_argument("--data", default=None, help="data directory (default tool/data)")
    args = ap.parse_args()
    app = create_app(args.data)
    print("Octa developer platform: http://%s:%d" % (args.host, args.port), flush=True)
    app.run(host=args.host, port=args.port, debug=False, threaded=True)


if __name__ == "__main__":
    main()
