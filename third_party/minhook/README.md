# MinHook

Version 1.3.4 (tag `v1.3.4`, commit `c3fcafdc10146beb5919319d0683e44e3c30d537`), from
<https://github.com/TsudaKageyu/minhook/archive/refs/tags/v1.3.4.tar.gz>.

- SHA-256 of the tarball: `1aebeae4ca898330c507860acc2fca2eb335fe446a3a2b8444c3bf8b2660a14e`. Upstream
  publishes no checksums or signatures.

Kept, byte-identical to the tarball: `include/MinHook.h`, everything in `src/` (with the Hacker
Disassembler Engine in `src/hde/`), `LICENSE.txt` and `AUTHORS.txt`. Left out: the build files and the
DLL resources.

Licence: BSD-2-Clause, for MinHook and for the Hacker Disassembler Engine (see `LICENSE.txt`).

Only `adapters/native/hook.c` includes its header. It is part of the native client adapters (Windows
x86 and x64, `make adapters-native`) and never of the server or the GUI client. It is built with its
own flags, without our warnings or `-Werror`.

To upgrade: download the new tag, record its hash and commit here, replace the files above, and run
the tests in `adapters/native/tests/` on Windows for both architectures.
