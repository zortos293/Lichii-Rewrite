# Lichii

A Nintendo Switch and Switch 2 emulator, written from scratch in C++26.

This repository is at an early stage and does not run games yet.

Lichii needs files from your own console. It does not include games, keys or
firmware, and this repository must never contain them.

## Building

On Ubuntu 24.04:

```sh
tools/setup.sh
cmake --workflow --preset linux
```

[AGENTS.md](AGENTS.md) has the other platforms and the rules for contributing.

## Licence

GPL-3.0-or-later. See [LICENSE](LICENSE). Code taken from other projects keeps
its original copyright lines.
