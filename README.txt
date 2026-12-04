GhostReader
===========
A read-only Markdown viewer, inspired by KDE GhostWriter.  No Qt, no browser engine.

  Windows/   Windows 7 or later, built with w64devkit (see Windows/README.txt)
  Linux/     GTK 3 + Cairo (see Linux/README.txt)

Each folder is self-contained: build it on its own system.  The layout engine (layout.cpp/.h)
and the Markdown parser (third_party/) are identical copies in both folders; run
./check_shared.sh to confirm they still match.  Always change them in both places.
