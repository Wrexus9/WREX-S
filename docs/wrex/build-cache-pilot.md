# WREX-S Windows compiler-cache pilot

## Why

E3 build attempt 4 (uncached native compilation) took approximately 75m29s
for the native configure/compile/install step (1,204 Ninja tasks), and 6m04s
for CTest. Its dependency cache was already restored in about 10 seconds.
Attempt 5 also restored built dependencies; this pilot does not change that
dependency job or interrupt the running workflow.

## What changes

- The existing manually dispatched Windows workflow now offers
  `compiler_cache`: `ccache` (default) or `off`.
- The existing upstream Windows build script accepts `--cache ccache`
  with clang-cl and Ninja. Reuse its compiler launchers instead of modifying
  CMake or the slicing engine. The upstream cache mode also normalizes debug
  paths and disables precompiled headers as appropriate; these are not
  changes to the slicing algorithm.
- Install upstream's pinned ccache action in installation-only mode. Cache
  only ccache's object directory, not a build tree, package, configuration
  database, credentials or installed user profiles.
- Partition cache entries by Windows image, dependency inputs, CMake/Ninja
  versions, x64 Release clang configuration, and the cache tool binary hash.
  Ccache validates the compiler's content and compilation inputs. Do not
  relax header or time-macro checks.
- Restore the most recent compatible snapshot. A unique run ID and attempt
  keep GitHub's immutable cache entries distinct. Each snapshot is limited
  by ccache's 3 GB target; GitHub's repository quota/eviction policy still
  applies. Do not delete existing dependency caches or grant Actions write
  permissions.
- A cache installation, key, restore, or initialization error falls back
  to an uncached compiler build; the build itself must still succeed.
  If a cached compilation fails, use the explicit `off` input for a
  subsequent diagnostic run rather than automatically starting another
  expensive compile.
- Retain full upstream tests, OPC packaging, CLI offline slice, E3 isolation
  checks, provenance, artifact hashes, and artifact publication gates.
  A successful native compile may save its objects if a later test fails;
  a failed native compile never publishes a cache snapshot.

## Measuring the improvement

1. Complete the currently running E3 acceptance path before adopting this
   workflow. Bring the pilot onto the persistent branch intended for
   subsequent native builds, without changing slicing behavior.
2. Run the next planned native developer build with `compiler_cache: ccache`.
   The initial compiler cache is cold. It may be as slow as (or slower than)
   an uncached compile while populating the cache. Check full tests and the
   verified portable artifact as usual.
3. Run the next planned small native change on that same branch. GitHub's cache
   scope is branch-sensitive: a new sibling branch is not guaranteed to
   restore the earlier branch's cache. Runner-image/toolchain/dependency
   changes and eviction can also cause misses.
4. Compare the native compile/install durations, restore/save duration, and
   cache hits, misses and uncacheable calls. The job summary and Windows
   diagnostics contain `compiler-build-timing.json` and (when initialized)
   `compiler-cache-stats.txt`. Check CMakeCache.txt for both C and C++
   compiler launchers if troubleshooting. Confirm the expected application
   change and the reference coin behavior.
5. A full uncached native compiler build remains available via
   `compiler_cache: off` for release validation or investigation of unusual
   failures. Dependencies are still reused when compatible. Neither mode
   skips tests or bypasses package verification.

## Development practice

- Changes only to roadmaps, documentation, independent WREX/WREX-C services,
  or standalone Python tests do not normally need a slicer binary build. Run
  their relevant lightweight checks instead.
- Isolate native changes and batch related C++ modifications where practical.
  A small implementation change can reuse unaffected objects; widespread
  header and ABI changes naturally invalidate more objects. Linking,
  configuration, packaging and tests still run.
- Do not measure success as an assumed duration. Accept this pilot only after
  the initial cached build and subsequent small-change build both pass the
  unchanged verification gates and measured wall time demonstrates a benefit.
  Do not call this a validated speedup until those runs complete.

References:
- GitHub Actions dependency caching reference:
  https://docs.github.com/en/actions/reference/workflows-and-actions/dependency-caching
- OrcaSlicer upstream `build_win.bat` and `.github/workflows/build_orca.yml`,
  which already support compiler caching.
