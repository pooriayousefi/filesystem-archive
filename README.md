# filesystem-archive

A single-header C++23 library by Pooria Yousefi for packing a directory tree into one portable binary file. It preserves regular file contents, relative names and empty directories. The header has no external dependencies.

## Build and run the tests

Use a C++23 compiler and standard library. Run these commands from the repository root. The compiler writes both executables directly into the current directory, so a fresh checkout needs no build directory.

```text
clang++ -std=c++23 -g -O0 -Wall -Wextra -Wpedantic -Werror -I include tests/api.cpp -o api
./api
clang++ -std=c++23 -O2 -Wall -Wextra -Wpedantic -Werror -I include tools/fsarchive.cpp -o fsarchive
```

If you already have a `build` directory, use `-o build/api` and `-o build/fsarchive` and run the executables from there. GCC users can substitute `g++` for `clang++`.

The C++ test executable takes no arguments. Each group creates its own temporary directory and attempts cleanup on scope exit, including after an exception. The tests require a writable temporary directory and permission to create symbolic links. Run them independently of the CLI.

A successful run prints the following output.

```text
[PASS] Empty directory and v1 encoding
[PASS] Binary, Unicode and deterministic round trip
[PASS] Ordered listing and resource limits
[PASS] Overwrite protection and recursive output
[PASS] Symbolic links
[PASS] Corruption and every truncated prefix
[PASS] Malformed paths and duplicate entries
7/7 test groups passed
```

Failed groups print a diagnostic and the remaining groups continue. The program returns zero only when every group passes. Checks remain active with `-DNDEBUG`. The tests exercise the public C++ API directly. They include independently encoded v1 data and a separate CRC implementation.

## Command line

For an existing folder named `documents`, run the following commands. Choose fresh output names for each run.

```text
./fsarchive pack documents backup.fsa
./fsarchive list backup.fsa
./fsarchive verify backup.fsa
./fsarchive extract backup.fsa restored
```

The CLI returns 0 on success, 1 on operation failure and 2 on invalid usage. Listing emits tab-separated type, byte count and relative path. Directory sizes are zero. Names are UTF-8. The extension is optional.

## Use in a C++ project

Copy [filesystem_archive.hpp](include/filesystem_archive.hpp) into your include directory. Compile with C++23 enabled.

```cpp
#include <filesystem_archive.hpp>
#include <iostream>

int main()
{
    namespace ar = pooriayousefi::archive;
    try
    {
        ar::pack("documents", "example.fsa");
        ar::verify("example.fsa");
        for (const auto& e : ar::list("example.fsa"))
        {
            std::cout << e.path << " (" << e.size << " bytes)\n";
        }

        ar::extract("example.fsa", "example-restored");
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
```

Both output paths must be new. Create their parents in advance. Place the archive outside the source directory. Existing files and restore directories are never merged or replaced.

## API and limits

| Function | Behavior |
|---|---|
| `pack(source, archive, limits)` | Orders entries by UTF-8 relative path and streams file bytes in 64 KiB blocks. Identical supported names and bytes give identical archives. |
| `verify(archive, limits)` | Scans all records, paths, parent relationships, sizes, checksum and end of input without writing files. |
| `list(archive, limits)` | Returns a verified `std::vector<entry>`. Each entry has `path`, `directory` and `size`. |
| `extract(archive, destination, limits)` | Verifies before creating the directory and validates again while writing. On failure it attempts to remove its own partial output. |

The final argument defaults to `pooriayousefi::archive::limits{}`. For example, restrict a restore to 128 MiB, 1,000 entries and eight levels with the following call.

```cpp
ar::extract("backup.fsa", "restored",
            {.bytes = 128ULL << 20, .entries = 1000, .depth = 8});
```

Default limits are 64 GiB of total payload, 100,000 entries, 4,096 bytes per relative path and 64 levels. Each component may have at most 255 bytes. Memory usage grows with the number and length of paths. Payload bytes stream through a fixed buffer. Packing and validation use ordered maps for path indexing. Extraction reads the archive twice.

## Safety and scope

- **Plaintext archive.** CRC32 detects accidental damage. It provides no confidentiality or authenticity. Use a separate authenticated encryption layer for private data.
- Work with a stable source and an exclusively controlled destination parent. Protect both paths against races, mounts and reparse points. The library uses path-based filesystem operations. Avoid untrusted extraction environments and concurrent modification.
- Absolute paths, dot components, separators inside names, invalid UTF-8, ASCII characters below 0x20, common Windows device names, duplicate paths and missing parents are rejected. Symlink entries and special files are unsupported. Target filesystems may impose further restrictions or fold case or Unicode names.
- The format stores directory contents. It omits the root name, permissions, timestamps, ownership, extended attributes and sparse layout. Hard links are copied as regular files. No compression, encryption, random access or incremental update is included.
- Partial output is visible while writing. Exception cleanup is best effort. Use private staging and verify successful completion before publishing. A crash may leave incomplete output. Keep an independent backup.

## Binary format v1

The format stays compatible with the ConglomeraDB toolkit v1 snapshots. The older native-width serializer used a different format.

| Field | Encoding |
|---|---|
| Header | Eight bytes `43 4f 4e 47 44 42 00 01` |
| Record type | One byte, 1 for directory or 2 for regular file |
| Name | Little-endian uint32 byte count followed by UTF-8 relative path with slash separators |
| Regular file only | Little-endian uint64 size followed by exactly that many bytes |
| End of records | One zero byte in place of a record type |
| Checksum | Little-endian CRC-32/ISO-HDLC covering header through end marker inclusive |

Parents precede children. No bytes may follow the checksum. Readers allow legacy toolkit traversal order. A successful verification cannot guarantee that the destination supports every name or has sufficient space.
