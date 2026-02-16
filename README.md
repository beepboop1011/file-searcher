# fsearch

A fast, multi-threaded file search tool written in C++. Searches by filename or file contents using regex patterns.

## Building

Requires a C++17 compiler with pthreads support.

```bash
# With make
mingw32-make

# Or directly
g++ -std=c++17 -O2 -march=native -pthread -o fsearch main.cpp searcher.cpp
```

## Usage

```
fsearch [OPTIONS] <pattern>
```

By default, searches filenames in the current directory. Use `-c` to search file contents instead.

### Options

| Flag | Description |
|---|---|
| `-d, --dir <PATH>` | Base directory to search (default: `.`) |
| `-c, --content` | Search file contents instead of filenames |
| `-i, --ignore-case` | Case-insensitive matching |
| `-l, --files-only` | Only print filenames with matches (content mode) |
| `-j, --threads <N>` | Number of worker threads (default: CPU count) |
| `-a, --all` | Include hidden/VCS directories (`.git`, `node_modules`, etc.) |
| `-s, --stats` | Print search statistics to stderr |
| `--max-size <BYTES>` | Max file size for content search (default: 256M). Supports `k`/`m`/`g` suffixes |
| `--no-color` | Disable colored output |
| `-h, --help` | Show help |

### Examples

```bash
# Find files ending in .cpp
fsearch '\.cpp$'

# Find files with "config" in the name under /etc
fsearch -d /etc config

# Search file contents for TODO or FIXME
fsearch -c 'TODO|FIXME'

# Case-insensitive content search in a specific directory
fsearch -c -i 'error' -d /var/log

# List only filenames containing "main"
fsearch -c -l main -d src

# Show performance statistics
fsearch -c -s 'pattern' -d /some/large/tree

# Use a single thread
fsearch -c -j 1 'pattern'

# Use -- to pass a pattern starting with -
fsearch -- '-debug'
```

### Exit codes

| Code | Meaning |
|---|---|
| 0 | At least one match found |
| 1 | No matches found |
| 2 | Error (invalid regex, etc.) |

## Performance

- **Literal patterns** (no regex metacharacters) use a `memchr`-accelerated fast path, typically 50-100x faster than regex
- **Memory-mapped I/O** for content search, with sequential-access hints to the OS
- **Parallel directory traversal** distributes work across all threads via a shared queue
- **Binary files** are automatically skipped (detected by null bytes in the first 512 bytes)
- Per-file output buffering avoids interleaved results between threads

## Project structure

```
work_queue.h    - Thread-safe work queue with automatic completion detection
searcher.h      - Search options, stats, memory-mapped file reader, searcher class
searcher.cpp    - Search engine implementation (directory traversal, matching, output)
main.cpp        - CLI argument parsing and entry point
Makefile        - Build configuration
```
