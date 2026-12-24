# Third-party software

The port's own code is GPL-2.0-or-later (see LICENSE). The VPK links these libraries into one executable (`eboot.bin`).
The license texts of Unicorn are shipped in the VPK.

| Library | Used for | License | Source |
|---|---|---|---|
| Unicorn Engine 2.1.4 (patched) | x86 emulation of the game code that is not translated | GPL-2.0 (as declared by the project; parts derived from QEMU) | https://github.com/unicorn-engine/unicorn |
| vitaGL | OpenGL on the Vita GPU | GPL-3.0 / LGPL-3.0 (both texts in the repository) | https://github.com/Rinnegatamante/vitaGL |
| vitaShaRK | runtime shader compilation | LGPL-3.0 | https://github.com/Rinnegatamante/vitaShaRK |
| math-neon | fast math on the Vita | TODO: no license file upstream, check the source headers of the VitaSDK package | https://github.com/vitasdk/packages |
| VitaSDK (newlib, libraries, stubs) | toolchain and system libraries | various, see https://vitasdk.org | https://github.com/vitasdk |
| zlib | compression | Zlib | https://zlib.net |

Used only while building, not linked into the VPK:

| Tool | Used for | License | Source |
|---|---|---|---|
| pcrecomp (lifter `lift32_cpu`) | translating x86 functions of the player's EXE into C | MIT | https://github.com/sp00nznet/pcrecomp |
| SW_RACER_RE | function names and addresses of the game, as a reference | AGPL-3.0 | https://github.com/tim-tim707/SW_RACER_RE |
| Unicorn / Capstone (Python) | build-time checks and the x86-vs-ARM differential test | GPL-2.0 / BSD-3-Clause | https://www.unicorn-engine.org, https://www.capstone-engine.org |

## Open license questions (TODO before a binary release)

- **Unicorn is GPL-2.0-only, vitaGL and vitaShaRK are (L)GPL-3.0.** Linked into one executable, these licenses are generally
  regarded as incompatible. The source release and the player build tool are not affected, since players build the VPK
  for themselves and do not distribute it. A prebuilt VPK for download would be affected. Options: ask the
  Unicorn/vitaGL authors, check the QEMU-derived Unicorn files (mostly GPL-2.0-or-later), or not distribute binaries.
- **math-neon** has no license file upstream. Check the headers of the copy VitaSDK ships.
- **SW_RACER_RE (AGPL-3.0):** the build reads function names from its headers. Check that no code or comment from it ends
  up in the generated sources or in this repository.
