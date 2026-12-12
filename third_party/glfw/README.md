# GLFW

Version 3.4, from <https://github.com/glfw/glfw/releases/download/3.4/glfw-3.4.zip>.

- SHA-256 of the zip: `b5ec004b2712fd08e8861dc271428f048775200a2df719ccf575143ba749a3e9`

Kept, byte-identical to the zip (paths below `glfw-3.4/`):

| File here | File in the zip |
|---|---|
| `include/GLFW/glfw3.h`, `include/GLFW/glfw3native.h` | `include/GLFW/` (the sources include `glfw3native.h`) |
| `src/*.c`, `src/*.h`, `src/*.m` | `src/`, without the Wayland backend (`wl_*`), the CMake files and the templates (`*.in`) |
| `LICENSE.md` | `LICENSE.md` |

Licence: zlib/libpng (see `LICENSE.md`).

Only the GUI client (`make client`, `make client-windows`; `docs/client.md`) uses it: the server
binary and the unit tests never link it. Only `src/gui/backend_glfw.c` includes its header. It is
built with its own flags (`GLFW_FLAGS` and the per-platform lists in the Makefile), without our
warnings or `-Werror`: Cocoa and NSGL on macOS, X11 and GLX on Linux and the BSDs (the X11
libraries are loaded at run time; their headers are needed to build), Win32 and WGL on Windows.

To upgrade: download the new release zip from the GitHub release page, check its hash against the
one GitHub shows, replace the files above (keep the same subset; add new sources the platform lists
need), update this README and the Makefile's source lists, and run `make client client-windows`.
