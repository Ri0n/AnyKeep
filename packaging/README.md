# Debian package profiles

AnyKeep uses separate Debian source-package profiles because APT resolves
`Build-Depends` before `debian/rules` is run. Qt major versions therefore
cannot be selected reliably with alternative dependencies in one control
file.

Available profiles:

- `qt6`: Qt 6, KF6 and Plasma 6 dependencies.
- `qt6-noble`: Qt 6 dependencies available in Ubuntu 24.04 Noble and Linux
  Mint 22.x. It uses system QXmpp 1.11 or newer when both the core and OMEMO
  components are available. Otherwise it builds QXmpp 1.15.1 with OMEMO as a
  bundled ExternalProject. Bundled QXmpp is linked statically into the XMPP
  plugin, so no private QXmpp shared libraries are shipped. KF6 integration
  and the Plasma 6 plasmoid are not built. The complete Noble profile is built
  with Clang because QXmpp's public coroutine templates also trigger GCC 13
  frontend crashes while compiling AnyKeep's XMPP plugin and tests.

Build binary and source packages with:

```sh
packaging/build-deb qt6-noble -us -uc
packaging/build-deb qt6 -us -uc
```

## Source uploads to Ubuntu PPAs

The PPA uses the existing system-Iris SDK profiles:
`sdk-ubuntu-24.04` (Noble) and `sdk-ubuntu-26.04` (Resolute).
Configure the target archive to provide the QCA3 and Iris development packages.
No bundled dependency downloads are enabled.

From a checkout containing the packaging scripts and the desired release tag:

```sh
packaging/prepare-source v4.0.30 noble '1~ubuntu24.04.1' ../ppa-anykeep/noble
packaging/prepare-source v4.0.30 resolute '1~ubuntu26.04.1' ../ppa-anykeep/resolute
```

The helper creates unsigned quilt source packages using the exact release
tree, writes the tag-derived version into the temporary upstream archive,
and selects the matching Debian profile in the temporary tree. Both Ubuntu
series share identical upstream archive bytes. No tracked file or working-tree
changelog is changed. Sign the resulting source changes using debsign and
upload with dput. Source preparation requires git, tar, gzip, dpkg-dev,
debhelper and the source package build-system helpers (dh-cmake and
dh-cmake-compat). The source builder itself resolves all Build-Depends
from APT. Existing native binary packaging continues to use
`packaging/build-deb`.

To publish through CI, use the protected GitHub environment `ppa-publish`
with variable `PPA_GPG_FINGERPRINT` and secrets `PPA_GPG_PRIVATE_KEY`
and `PPA_GPG_PASSPHRASE` (if the key is passphrase-protected). Restrict
the environment to the master branch. The upload target is fixed to
`ppa:rion4ik/anykeep`; its dependency archive is `ppa:psi-plus/libs`.

```sh
gh workflow run ppa-source.yml --ref master -f release_tag=v4.0.30 -f revision=1 -f publish=true
```

Omit `publish=true` to prepare unsigned artifacts only. Publishing is allowed
only from master, after both source-package jobs succeed, for an existing
non-prerelease GitHub release. Each Ubuntu series gets its own Debian version
suffix. A previously accepted version is skipped; increment the revision for
a new packaging attempt. Check Launchpad for source acceptance and build
results after upload.

The legacy qt6-noble QXmpp profile is not suitable for a network-isolated PPA.

The selected Qt major is copied into `debian/build-profile.mk`, so it remains
part of the generated source package and is used later by the binary package
builder. The tracked `debian/control` and `debian/build-profile.mk` files are
restored when the command exits.

When a suitable system QXmpp is unavailable, the Noble profile downloads the
checksum-pinned official QXmpp release tarball during a local build. For a
network-isolated build, unpack the same release beforehand and configure with:

```sh
-DANYKEEP_BUILD_BUNDLED_QXMPP=ON \
-DANYKEEP_QXMPP_SOURCE_DIR=/path/to/qxmpp-1.15.1
```

Set `-DANYKEEP_BUNDLED_QXMPP_STATIC=OFF` to build and package private shared
QXmpp libraries instead.

Set `-DANYKEEP_ENABLE_X11=OFF` for a Wayland-only AnyKeep build. This removes the
GNOME plugin's X11 activation helper and disables the Linux base-integration
plugin, whose global-shortcut implementation requires X11. AnyKeep will not
search for or link directly to X11 in this mode.

For a Debian profile build, pass additional CMake options through the
environment, for example:

```sh
ANYKEEP_CMAKE_EXTRA_ARGS=-DANYKEEP_ENABLE_X11=OFF admin/debbuild.sh qt6-noble
```

An arbitrary package builder can be run under a selected profile after `--`:

```sh
packaging/build-deb qt6-noble -- gbp buildpackage -us -uc
```
