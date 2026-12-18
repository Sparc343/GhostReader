GhostReader  -  version 0.5.0
===========================
A read-only Markdown viewer, inspired by KDE GhostWriter.  No Qt, no browser engine.

  Windows/   Windows 7 or later, built with w64devkit (see Windows/README.txt)
  Linux/     one static program with no library dependencies at all (see Linux/README.txt).
             Building needs g++/make (32-bit: also gcc-multilib g++-multilib); RUNNING a compiled
             binary needs nothing installed.

Each folder is self-contained: build it on its own system.  The layout engine (layout.cpp/.h)
and the Markdown parser (third_party/) are identical copies in both folders; run
./check_shared.sh to confirm they still match.  Always change them in both places.
