# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Added `rsig::lifetime` to skip callbacks that have yet to enter during receiver shutdown and wait for callbacks already admitted to finish.
- Added `rsig::weak_bind` to keep a shared receiver alive during a callback and skip the callback if the receiver has expired.

## [0.3.0] - 2026-12-10

### Added

- Introduced `basic_signal` with compile-time dispatcher policies for custom execution strategies.
- Custom dispatchers define the return type of `emit()`, allowing fire-and-forget dispatch (`void`), futures and other completion handles.
- Added support for move-only observers and persistent callable identity.
- Enabled recursive emission and connecting or disconnecting observers during emission.
- Added installable CMake package configuration and the `rsig::rsig` target.

### Changed

- Emission takes a snapshot of observers and releases the registration mutex before dispatch. Concurrent emissions may invoke the same observer concurrently.
- Disconnection removes observers from future snapshots without waiting for or cancelling outstanding invocations.
- The observer count returned by `emit()` is now a contract of `serial_dispatch`, rather than `basic_signal`. The return type and behaviour of ordinary `rsig::signal` emissions remain unchanged on successful completion.
- `signal<Args...>` is now an alias for `basic_signal<serial_dispatch, Args...>`. Ordinary signal declarations and usage remain unchanged.
- Updated the build to CMake 4.2 and CTest discovery. Removed the standalone Visual Studio solution and project files.
- CMake package compatibility is restricted to the same minor version during initial development.

### Fixed

- Observer destruction on disconnection occurs outside the registration mutex, avoiding reentrant destructor deadlocks.

## [0.2.1] - 2026-05-21

### Fixed

- Adds include to utility for std::exchange.

## [0.2.0] - 2025-11-27

### Added

- Made signal movable.
- Added slot for automatic disconnection.

### Deprecated

- Marked mem_fun for deprecation.

### Fixed

- Updated CMake build environment to 4.0
- Updated Visual Studio build environment to v143 and C++20

## [0.1.1] - 2022-07-10

### Fixed

- Improve mem_fun to acomodate const and noexcept variants.

## [0.1.0] - 2022-04-19

### Added

- Implement basic signal handling.
- Implement utility mem_fun to simply connection to member functions.

[Unreleased]: https://github.com/rioki/rsig/compare/v0.3.0...master

[0.1.0]: https://github.com/rioki/rsig/commits/v0.1.0
[0.1.1]: https://github.com/rioki/rsig/compare/v0.1.0...v0.1.1
[0.2.0]: https://github.com/rioki/rsig/compare/v0.1.1...v0.2.0
[0.2.1]: https://github.com/rioki/rsig/compare/v0.2.0...v0.2.1
[0.3.0]: https://github.com/rioki/rsig/compare/v0.2.1...v0.3.0
