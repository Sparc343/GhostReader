#!/bin/sh
# GhostReader keeps one copy of the shared code in each folder so that Windows/ and Linux/
# can each be built on their own.  Run this to confirm the copies are still identical.
cd "$(dirname "$0")" || exit 1
status=0
for f in src/layout.h src/layout.cpp; do
    if cmp -s "Windows/$f" "Linux/$f"; then echo "same:      $f"; else echo "DIFFERENT: $f"; status=1; fi
done
if diff -rq Windows/third_party Linux/third_party >/dev/null; then echo "same:      third_party/"; else echo "DIFFERENT: third_party/"; status=1; fi
exit $status
