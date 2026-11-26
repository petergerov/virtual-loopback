# Releasing

## What gets built

| Command | Output |
|---|---|
| `make` | `build/VirtualLoopback.driver`: universal (arm64 + x86_64), signed |
| `make pkg` | `build/VirtualLoopback-<version>.pkg` and `build/VirtualLoopback-<version>.dmg` |

Debug symbols are written to `build/obj/VirtualLoopback.dSYM`, outside the bundle. Keep that
file for every release you ship: it's what turns a crash report from users into readable
function names.

The version is `VERSION` at the top of the `Makefile`.

## Signing

| `SIGN_ID` | Result | Use for |
|---|---|---|
| `-` (default) | ad-hoc signature | your own machine |
| `"Developer ID Application: Name (TEAMID)"` | Developer ID signature with hardened runtime and secure timestamp | distribution |

```sh
make clean
make pkg SIGN_ID="Developer ID Application: Your Name (TEAMID)"
```

The timestamp needs a network connection to Apple. Run `make clean` first so the driver is
re-signed rather than reused from an ad-hoc build.

## The installer package

`scripts/make-pkg.sh`, run by `make pkg`, produces:

- a **component package** that installs `VirtualLoopback.driver` into
  `/Library/Audio/Plug-Ins/HAL`. Its preinstall script removes any previous version; its
  postinstall script restarts Core Audio. The bundle is marked *non-relocatable*, so Installer
  always writes to the HAL folder instead of "upgrading" a stray copy elsewhere on disk;
- a **product archive** (the `.pkg` users open) wrapping it, limited to macOS 11+ on arm64 and
  x86_64;
- a **disk image** with the `.pkg`, an *Uninstall Virtual Loopback.command* (asks for the
  administrator password when double-clicked), and the README.

| Variable | Effect |
|---|---|
| `INSTALLER_ID` | `"Developer ID Installer: Name (TEAMID)"`: signs the `.pkg` (this is a separate certificate from *Developer ID Application*) |
| `NOTARY_PROFILE` | name of a `notarytool` keychain profile: notarizes and staples the `.pkg` |

## Notarization

Gatekeeper blocks downloaded installers unless they are signed with a Developer ID Installer
certificate and notarized. One-time setup:

```sh
xcrun notarytool store-credentials my-notary-profile \
      --apple-id you@example.com --team-id TEAMID     # prompts for an app-specific password
```

Then a full release build:

```sh
make clean
make pkg SIGN_ID="Developer ID Application: Your Name (TEAMID)" \
         INSTALLER_ID="Developer ID Installer: Your Name (TEAMID)" \
         NOTARY_PROFILE=my-notary-profile
```

## Release checklist

1. Bump `VERSION` in the `Makefile`.
2. `make clean && make test && make mutation-test`
3. `sudo make install && make livetest`, and also `make livetest` with `-r 96000` and `-r 44100`
   (run `build/vlb-livetest -r …` directly).
4. Build the signed, notarized package (above).
5. Check the package: `pkgutil --check-signature build/VirtualLoopback-*.pkg` and
   `spctl --assess --type install build/VirtualLoopback-*.pkg`.
6. Install from the `.dmg` on a clean machine and run `make livetest` there.
7. Archive `build/obj/VirtualLoopback.dSYM` with the release.

## Forks

If you publish your own build, change `BUNDLE_ID` (see
[Configuration](configuration.md#changing-the-bundle-identifier)) and the factory UUID in
`driver/Info.plist.in` (`uuidgen`). Two drivers with the same identity can't be installed
side by side.
