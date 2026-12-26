# Third-party notices

## NanoApps upstream

The device integration targets and adapts the open-source project:

- Repository: https://github.com/nfzerox/NanoApps
- License: MIT
- Upstream license notices must be retained. The upstream license includes copyright notices for nfzerox, Merquice, Raphmatt, Nikita Shimkus, ipodhax, and silverutil. These are third-party attribution notices, not personal information belonging to the Darwin project maintainer, and must not be removed from redistributed upstream-derived portions.

The MIT license text from the upstream project:

```text
MIT License

Copyright (c) 2026 nfzerox
Copyright (c) 2026 Merquice
Copyright (c) 2026 Raphmatt
Copyright (c) 2026 Nikita Shimkus
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

The upstream repository's `LICENSE` also contains separate MIT notices for `ipodhax` (Copyright (c) 2023 760ceb3b9c0ba4872cadf3ce35a7a494) and `silverutil` (Copyright (c) 2023 Spotlight). Keep those notices with any redistribution of those components.

## Rust desktop dependencies

The Windows manager uses `eframe`, `rfd`, `image`, and `windows-sys`. Cargo resolves exact dependency versions from the manifest/lockfile and each crate retains its own license and authorship metadata. Review the resolved dependency tree before publishing binary redistributions.
