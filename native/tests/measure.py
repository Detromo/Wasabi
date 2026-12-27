"""Size, start time, memory and idle CPU of a test copy of Wasabi. Usage: measure.py <test build of Wasabi.exe>

Prints the numbers, taken on a hidden desktop (see drive.py). Fails if the program is 716800 bytes (700 KB) or more.
"""
import os
import sys
import time

import drive

LIMIT = 700 * 1024
IDLE_SECONDS = 5


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    program = os.path.abspath(sys.argv[1])
    drive.require_desktop()
    real = drive.RealFolders()
    size = os.path.getsize(program)
    print(f"Size:       {size} bytes (limit {LIMIT}, {LIMIT - size} to spare)")
    box = drive.Sandbox(program)
    try:
        box.write_settings()
        for label in ("first", "again"):  # the first start of a new copy also waits for the virus scanner
            with drive.Wasabi(box) as app:
                print(f"Start time: {app.start_seconds:.2f} s ({label})")
                if label == "again":
                    time.sleep(2)  # let the start finish
                    used, began = app.cpu_seconds(), time.monotonic()
                    time.sleep(IDLE_SECONDS)  # the thing measured, not a wait for something
                    share = (app.cpu_seconds() - used) / (time.monotonic() - began) * 100
                    working, private = app.memory()
                    print(f"Memory:     {working / 2**20:.1f} MB working set, {private / 2**20:.1f} MB private")
                    print(f"Idle CPU:   {share:.2f} % of one core over {IDLE_SECONDS} s")
                app.close()
        recorded = box.recorded()
    finally:
        box.remove()
        real.report()
    isolated = drive.isolation_report()
    if recorded:
        print("FAIL: the test copy recorded from the microphone")
    if recorded or not isolated:
        sys.exit(1)
    if size >= LIMIT:
        print(f"FAIL: Wasabi.exe is {size} bytes; it must be under {LIMIT}")
        sys.exit(1)


if __name__ == "__main__":
    main()
