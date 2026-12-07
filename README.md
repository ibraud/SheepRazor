# sheepshaver-seamless

A fork of SheepShaver that shows classic Mac OS windows on the host desktop as
individual windows, without an emulator frame or guest desktop.

Status: early. Seamless mode is not implemented yet. See [PLAN.md](PLAN.md).

## Origin

Forked from [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu),
itself a fork of [cebix/macemu](https://github.com/cebix/macemu). The whole
macemu tree is kept, with history, because SheepShaver shares sources with
Basilisk II. The upstream README is in [README.upstream.md](README.upstream.md).

Git remotes used for merging: `upstream` (kanjitalk755) and `cebix`.

## Requirements

- A PowerPC Macintosh ROM and a copy of Mac OS (target: 9.0.4). Neither is
  included, and neither may be added to this repository.
- SDL3, GMP and MPFR.

## Build

See [README.upstream.md](README.upstream.md) for the upstream build steps.
Fork-specific build scripts will be documented here as they are added.

## License

GNU General Public License, version 2 or later, as for upstream. See
[LICENSE](LICENSE).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).
