The ngmap decoder of <https://github.com/ngspades/server> (`common/ngmap`,
MIT, `LICENSE`), with stb_image (public domain). Copied unchanged; built
without the encoder and without version 1 of the format, which needs zlib
(`NGMAP_NO_ENCODER`, `NGMAP_NO_ZLIB`).

`zstd` is upstream's single-file decoder of zstd 1.5.7 (BSD,
`zstd/LICENSE`). `zstd_prefix.h` renames its symbols, so that it can be
linked next to another zstd, such as the one a static libcurl brings.
