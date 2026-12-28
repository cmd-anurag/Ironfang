#!/usr/bin/env python3
"""UCI shim: run an engine, lowercase the promotion piece in its bestmove / ponder moves.

  lowerpromo.py <engine binary> [args...]

Willow 4.0 answers `bestmove d7d8Q`; UCI wants `d7d8q`, and fastchess scores the uppercase form
as an illegal move (a forfeit). Everything else passes through unchanged, line by line.
"""
import re
import subprocess
import sys
import threading

MOVE = re.compile(r"\b([a-h][1-8][a-h][1-8])([QRBN])\b")


def main():
    proc = subprocess.Popen(sys.argv[1:], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)

    def pump_in():
        for line in sys.stdin:
            proc.stdin.write(line)
            proc.stdin.flush()
        proc.stdin.close()

    threading.Thread(target=pump_in, daemon=True).start()
    for line in proc.stdout:
        if line.startswith("bestmove"):
            line = MOVE.sub(lambda m: m[1] + m[2].lower(), line)
        sys.stdout.write(line)
        sys.stdout.flush()
    sys.exit(proc.wait())


if __name__ == "__main__":
    main()
