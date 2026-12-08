# Test data provenance

Fixtures for `quirewise_deflate_test`, `quirewise_deflate_fuzz_smoke` and
`quirewise_deflate_tool`. Test inputs only; nothing here is installed, exported
or shipped in the release packages.

## `deflate/sample.txt`

A synthetic text payload (300 repetitions of one line, 12,000 bytes). Generated
text, not third-party content.

## `deflate/sample.zlib`, `deflate/sample.gz`

The same payload compressed with Python's reference `zlib` (level 9) and
`gzip` modules, with a fixed mtime of 0 for a reproducible gzip header. They
exist so the CLI test can prove interoperability with a reference DEFLATE
implementation in both directions, rather than only self-consistency.
