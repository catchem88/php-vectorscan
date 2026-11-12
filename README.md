# php-vectorscan

A PHP extension that exposes the [Vectorscan](https://github.com/VectorCamp/vectorscan) high-performance regular expression engine to PHP. Compile many patterns into a single database and scan large payloads much faster than PCRE for multi-pattern matching.

The built extension lives in `res/`:

- `res/vectorscan.so` - the PHP extension
- `res/libhs.so.5` -> `res/libhs.so.5.4.14` - the Vectorscan shared library it links against
- `res/vectorscan.version` - the Vectorscan version the extension was built with

The extension has an `$ORIGIN` runpath, so `res/vectorscan.so` loads `libhs.so.5` from the same directory without `LD_LIBRARY_PATH`.

## Features

- Compile one or thousands of patterns into one databases (`hs_compile_multi`).
- Block, streaming and vectored scanning modes.
- Match collection as arrays or zero-allocation match counting.
- Per-match PHP callbacks with early termination.
- Hyperscan flags: caseless, dotall, multiline, singlematch, allowempty, utf8, ucp, prefilter, SOM leftmost.
- Database size/info introspection and serialize/deserialize for persistence.
- Reusable `Scanner`/`Stream` objects with their own scratch space.

## Requirements

- Linux x86-64 (the shipped binary was built on Ubuntu 24.04 under WSL2)
- PHP 8.0+ NTS/ZTS; the shipped binary targets PHP 8.5 (API `20250925`)
- To build: `phpize`, `php-config`, a C compiler, CMake, Boost headers, Ragel, and a built Vectorscan

## Build

Build Vectorscan first, then point the extension at its install prefix:

```bash
cd /path/to/php-vectorscan
phpize8.5
./configure --with-php-config=/usr/bin/php-config8.5 --with-vectorscan=/path/to/vectorscan/prefix
make -j"$(nproc)"
```

`config.m4` looks for `DIR/include/hs/hs.h` and `DIR/lib/libhs.so`, and adds an `$ORIGIN` runpath. The resulting module is `modules/vectorscan.so`; copy it and the matching `libhs.so.5*` next to each other.

## Load

```bash
php -d extension=/path/to/res/vectorscan.so -r 'echo vectorscan_version(), PHP_EOL;'
```

Or in `php.ini` / `conf.d`:

```ini
extension=/path/to/res/vectorscan.so
```

## Quick start

```php
<?php

use VectorScan\Database;
use VectorScan\Scanner;

$db = new Database(
    ['error\d+', 'timeout', 'failed to \w+'],
    [],
    [1, 2, 3]
);

$scanner = new Scanner($db);

$matches = $scanner->scan('a timeout and error42 happened');
// [['id' => 2, 'from' => 0, 'to' => 8], ['id' => 1, 'from' => 0, 'to' => 20]]

$count = $scanner->scanCount('a timeout and error42 happened'); // 2
```

## API

### `VectorScan\Database`

```php
public function __construct(
    array $patterns,
    array $flags = [],
    array $ids = [],
    int $mode = self::MODE_BLOCK
)
```

- `$patterns` - non-empty list of PCRE-subset regex strings. Patterns are NUL-terminated internally, so an embedded NUL byte is rejected.
- `$flags` - empty, or one integer flag mask per pattern.
- `$ids` - empty, or one integer id per pattern. Defaults to the pattern index. Ids are reported back in matches.
- `$mode` - `MODE_BLOCK` (default), `MODE_STREAM` or `MODE_VECTORED`.

Throws `RuntimeException` with the pattern index and compiler message on invalid patterns, and `ValueError` on invalid arguments.

Methods:

- `getMode(): int`
- `getPatternCount(): int`
- `getSize(): int` - compiled database size in bytes
- `info(): string` - e.g. `Version: 5.4.14 Features: AVX2 Mode: BLOCK`
- `serialize(): string` - raw Vectorscan serialized database
- `static deserialize(string $data, int $mode): Database` - rebuild a database; pass the mode it was compiled with. The serialized form does not carry pattern ids/count, so `getPatternCount()` returns `0` on a deserialized database.

### `VectorScan\Scanner`

Block and vectored databases.

```php
public function __construct(Database $database)
public function scan(string $data, ?callable $callback = null): array
public function scanCount(string $data): int
public function scanVector(array $chunks, ?callable $callback = null): array
```

- `scan()` returns a list of `['id' => int, 'from' => int, 'to' => int]`.
- `scanCount()` counts matches without allocating result arrays.
- `scanVector()` only works with a `MODE_VECTORED` database; it treats `$chunks` as one logical buffer.
- The optional callback receives `($id, $from, $to)`. Return `false` to stop scanning; matches collected so far are returned.

Without `FLAG_SOM_LEFTMOST`, `from` is `0` and only `to` (end offset) is meaningful. With SOM enabled, `from` is the start offset.

### `VectorScan\Stream`

Streaming databases.

```php
public function __construct(Database $database)
public function scan(string $chunk, ?callable $callback = null): array
public function close(?callable $callback = null): array
public function reset(?callable $callback = null): array
public function isClosed(): bool
```

`scan()` feeds one chunk and returns matches ending inside it. Offsets are absolute from the start of the stream. `close()` flushes pending matches and closes the stream. `reset()` restarts the stream at offset 0. A closed stream cannot be reused.

### Constants (`VectorScan\Database`)

`MODE_BLOCK`, `MODE_STREAM`, `MODE_VECTORED`,
`FLAG_CASELESS`, `FLAG_DOTALL`, `FLAG_MULTILINE`, `FLAG_SINGLEMATCH`, `FLAG_ALLOWEMPTY`,
`FLAG_UTF8`, `FLAG_UCP`, `FLAG_PREFILTER`, `FLAG_SOM_LEFTMOST`.

### Functions

- `vectorscan_version(): string` - the loaded Vectorscan version, e.g. `5.4.14 2026-11-12`
- `vectorscan_valid_platform(): bool` - whether the current CPU is supported

## Benchmark

`tests/benchmark.php` compares PHP `preg_match_all()` with the extension on the same payloads and pattern sets. Results below are the minimum of 20 iterations (15 for scenario 2), measured on:

- Intel Core Ultra 7 155H, 22 threads, WSL2 Ubuntu 24.04
- PHP 8.5.8 NTS
- Vectorscan 5.4.14, `FAT_RUNTIME=OFF`, `BUILD_AVX2=ON`

### Scenario 1 - 8 regex patterns over 8 MB

| Engine | Min time | Throughput |
| --- | ---: | ---: |
| PHP `preg_match_all` | 10.916 ms | 732.9 MB/s |
| `Scanner::scan` (match arrays) | 1.370 ms | 5,837.5 MB/s |
| `Scanner::scanCount` (count only) | 1.281 ms | 6,247.3 MB/s |

Speedup over PCRE: **7.97x** for match arrays, **8.52x** for counting.

### Scenario 2 - 1000 literal patterns over 4 MB

| Engine | Min time | Throughput |
| --- | ---: | ---: |
| PHP `preg_match_all` | 64.526 ms | 62.0 MB/s |
| `Scanner::scanCount` | 0.712 ms | 5,621.3 MB/s |

Speedup over PCRE: **90.68x**.

Note: the two engines report matches differently. Vectorscan reports one event per pattern-end position, while PCRE reports leftmost matches, so match counts are not directly comparable (418 vs 730 in scenario 1). The benchmark measures scan throughput, not identical match semantics.

Reproduce with:

```bash
php -n -d extension="$PWD/res/vectorscan.so" tests/benchmark.php
```

## Builder

`res/builder.sh` (Linux/WSL), `res/builder.cmd` (Windows) and `res/builder.ps1` (PowerShell wrapper) check the latest tag of `VectorCamp/vectorscan` and rebuild when it is newer than `res/vectorscan.version`.

```bat
:: Windows
res\builder.cmd
res\builder.cmd -Check
res\builder.cmd -Force
```

```powershell
# PowerShell (use -ExecutionPolicy Bypass if scripts are disabled)
powershell -ExecutionPolicy Bypass -File res\builder.ps1 -Check
```

```bash
# inside WSL/Linux
bash res/builder.sh
bash res/builder.sh --check
bash res/builder.sh --force
```

What it does:

1. Queries upstream tags with `git ls-remote` (no GitHub API rate limit) and picks the highest semver, including tags named like `vectorscan/5.4.14`.
2. Compares it with the version recorded in `res/vectorscan.version`.
3. If newer (or `--force`), creates a temporary `git worktree` at that tag so your checkout is not modified, builds Vectorscan as a Release shared library into `.build/prefix`.
4. Rebuilds the PHP extension against that prefix.
5. Loads the freshly built `.so` in a PHP process to verify its version.
6. Only after verification, atomically replaces `res/vectorscan.so`, `res/libhs.so.5*` and `res/vectorscan.version`.

Options and environment overrides are documented at the top of `res/builder.sh` (`VECTORSCAN_SRC`, `VECTORSCAN_REPO`, `PHPIZE`, `PHP_CONFIG`, `PHP_BIN`, `JOBS`). Build logs go to `.build/logs/`.

The builder defaults to `FAT_RUNTIME=OFF` because the `simde` submodule is not initialized in the source checkout; it enables `BUILD_AVX2=ON`, so the resulting binary requires an AVX2-capable CPU. If you initialize `simde`, you can remove both flags from the builder for a fat runtime binary that works across x86-64 CPUs.

## Limitations

- Patterns and scan data are length-limited by Vectorscan's 32-bit scan API (4 GiB per call/chunk).
- A `Database` can only be used with objects matching its mode (`Scanner` for block/vectored, `Stream` for stream).
- `Scanner` and `Stream` objects keep their own scratch space and are not safe to share between threads.
- The shipped `.so` targets PHP 8.5 on x86-64 Linux with AVX2; rebuild it for other PHP versions, architectures or older CPUs.

## Credits

Built on [Vectorscan](https://github.com/VectorCamp/vectorscan), the portable fork of Intel Hyperscan.
