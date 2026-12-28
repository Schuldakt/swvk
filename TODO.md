# TODO

- [x] **Decide whether the file I/O API needs to be thread-safe** — decided 2026-12-25: no. The
  shader cache, its only user, holds one mutex for every access to its two files, as upstream
  does.
  Original note: (`src/util/include/util/file.hxx`)
  - When: after `file.cxx` is fully ported from upstream `src/util/util_file.cpp` and tested.
  - Check how the only upstream user, `DxvkShaderCache` (`m_lutFile`, `m_binFile`), calls
    `util::File`, and whether it already serializes access with its own lock.
  - If it is needed, prefer positional I/O over a mutex: `ReadFile`/`WriteFile` with an offset
    in `OVERLAPPED` on Windows, `pread`/`pwrite` elsewhere. That makes `read` and `write` safe
    with no lock; only `append` would still need one.
  - This changes behavior from upstream, so it is a separate step from the port.
