# Changelog

All notable changes to rea-jackcess are documented here. The project follows semantic versioning
for public API changes; pre-1.0 releases may still change the API between minor versions.

## Unreleased

### Developer workflow

- Added CMake presets, labeled test suites and [standalone examples](examples/README.md).
- Fixed test configuration when the CLI or PGeo adapter is disabled.
- Split database handles, cursor operations and the Jet4/ACE writer into [focused modules](src/ARCHITECTURE.md). Public headers and installed target names are unchanged.

### Compatibility baseline

Source snapshot `c2021d2` includes the `0.2.0-edit-preview` ordinary-table editing
milestone and the following later changes. The preview remains a milestone candidate.

- Create ACE V2007/V2010/V2016/V2019 databases from pinned templates. Edit supported Jet4 and
  ACE tables, append columns, and maintain supported indexes, relationships and property maps.
- Extend Jet4 and ACE system catalogs as pages fill, and merge multi-level Jet4 index nodes
  after deletions. The fixed JAR checks cover 600 tables in Jet4 V2000/V2003 and ACE V2016/V2019.
- Evaluate a subset of default, validation and calculated-column expressions. Append items to
  existing ACE multi-value, attachment and version-history columns.
- Support writing encoded pages through a caller-supplied `PageCodec::encode_page`.
- Copy existing PGeo files with `Dataset::clone_to`. GDAL and ArcGIS geometry interoperability
  remain unverified for this operation.

See the [editing milestone record](plan/Jackcess-C++重写/19-普通表可编辑发布记录.md)
and the [write alignment record](plan/Jackcess-C++重写/21-完整写入对齐路线图.md)
for the evidence and remaining gaps.

## 0.1.0 - 2026-11-28

First scoped read-only release.

- Jet3, Jet4 V2000/V2003, ACE V2007/V2010/V2016/V2019 reads for ordinary tables: schema, rows,
  values, indexes, relationships, property maps and saved-query metadata.
- Jet3 code pages 1252/819/28591/936/932/1251, including real 936/932 corpora.
- ACE complex columns: conceptual/flat-table links and typed read-only values for multi-value,
  attachment, version-history and unsupported values.
- ACE `EXT_DATE_TIME`, calculated-column result types and stored results (no formula evaluation).
- PGeo adapter: layer enumeration, OBJECTID, typed attributes and raw SHAPE bytes.
- CSV export/import for ordinary tables and complex foreign keys.
- Read-only `PageCodec` contract; encoded or encrypted databases are rejected without a codec.
- CMake install/export package (`find_package(rea_jackcess CONFIG REQUIRED)`) and pkg-config file.
- Linux x86_64/ARM64 CI, sanitizer builds, performance gate, and a libFuzzer target.

Known limitations are documented in `plan/Jackcess-C++重写/16-可读特性与已知差异.md`, including
AR-10 (real non-marked LONG complex foreign key), encrypted page decryption, Jet3 text-key equality
lookup, and the alternate DAO extended-date "second form".
