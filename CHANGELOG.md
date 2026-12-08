# Changelog

All notable changes to this project are documented here. The format follows
Keep a Changelog and the project adheres to Semantic Versioning.

## [Unreleased]

## [0.9.0] - 2026-12-08

First release as a standalone repository; split out of `quirewise-base` so PNG
(and any future consumer) can take DEFLATE without pulling the whole legacy
compression module.

### Added

- Public C API in the `qwdeflate_` namespace: raw/zlib/gzip inflate (exact and
  bounded), raw and stored-block deflate, zlib deflate, output bounds, CRC-32
  and Adler-32.
- `QwDeflateInflateStatus` with `OUTPUT_FULL` retry semantics.
- `deflatecmd` command line tool.
- CMake package config and install rules.
- Robustness suite with output canaries over truncations and mutations.
- CLI test that proves interoperability both ways with Python's `zlib`
  (reference decodes our streams; we decode reference gzip).

### Changed

- The status constants are the public enum instead of a file-local anonymous
  enum, so the stricter warning set has no enum-conversion noise.
- Code compiles warning-free under `-Wall -Wextra -Wpedantic -Wshadow
  -Wstrict-prototypes -Wmissing-prototypes` (the host package enabled none).
