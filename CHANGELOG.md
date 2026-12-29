# Changelog

## 0.4.0 - 2026-12-29

### Added

- Support recursive glob patterns on OpenDAL storage backends.
- Return object metadata as a DuckDB struct with `opendal_stats(uri)`.

### Fixed

- Use conditional writes for exclusive file creation and check the ETag observed at open when reading.

### Changed

- Stream directory listings, use directory hints for prefix checks, and use native recursive deletion when supported.
- Reuse object size and stat results to reduce remote requests.
- Upgrade OpenDAL to `v0.60.0`. Its C++ binding requires Rust 1.95 or newer.

## 0.3.1 - 2026-11-23

### Changed

- Upgrade DuckDB to `v2.0.1`.

## 0.3.0

### Fixed

- Check remote JSON results and native OpenDAL stat errors in inherited HTTPFS tests.
- Exercise timeout/retry settings with HTTP reads instead of unrelated memory-backend writes.

### Changed

- Upgrade DuckDB to `v2.0.0` and extension-ci-tools to the latest commit.
- Upgrade OpenDAL to upstream main commit `39f6bc7d91534b17e1c0182cb556aeab6cfd6742`.
- Require C++17 throughout the extension and publish the `0.3.0` release metadata.
- Use constexpr string views for global setting, description, service, and secret-name constants.
- Adapt configuration and secret registration to DuckDB's Identifier APIs.
- Reuse DuckDB metadata version tags and secret access helpers.
- Pass OpenDAL's native option container directly, removing ownership-conversion adapters.
- Update static registration and prebuilt-library unit-test linkage for DuckDB v2.

## 0.2.1

### Added

- Implement batch deletion ([#45])

[#45]: https://github.com/dentiny/duckdb-opendal-filesystem/pull/45

### Updated

- Update DuckDB and extension-ci-tools to `v1.5.6`.

- Update OpenDAL ([#45])

[#45]: https://github.com/dentiny/duckdb-opendal-filesystem/pull/45

## 0.2.0

### Added

- Add retry and timeout layer ([#38])

[#38]: https://github.com/dentiny/duckdb-opendal-filesystem/pull/38

### Fixed

- Integrate with OpenDAL streaming writer instead of blocking writer ([#39])

[#39]: https://github.com/dentiny/duckdb-opendal-filesystem/pull/39

## 0.1.1

### Changed

- Bump all submodules to DuckDB `v1.5.5`.

- Pin OpenDAL to the latest upstream `main` commit.
