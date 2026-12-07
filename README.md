# miniposix-core — the Miniposix binary package repository

`miniposix-core` builds every Miniposix system package as a static musl
tarball, signs the index, and publishes both as a GitHub release. Installed
systems fetch packages from here with `pkg`.

```
packages/<name>/{build,version,sources,checksums}   recipes (source of truth)
scripts/build-repo.sh                               build + package + sign
keys/miniposix-core.pub                             RSA-3072 key that pkg trusts
.github/workflows/packages.yml                      weekly update/build/publish
```

## Layout of a published repository

The workflow publishes one rolling release tagged `current`:

```
index                # name<TAB>version<TAB>sha256<TAB>size<TAB>file
index.sig            # RSA-3072/SHA-256 signature over index, byte for byte
miniposix-core.pub   # public key (also shipped in /etc/pkg of the OS image)
<name>@<version>.tar.gz (one per package)
```

`pkg` always verifies `index.sig` before reading the index and then verifies the
SHA-256 of every tarball it downloads against the signed index. A missing key,
a bad signature or a mismatching hash aborts the install; there is no unsigned
fallback path.

## Using it

```sh
pkg update            # fetch and verify the index
pkg search            # list available packages
pkg install curl      # binary from the repository, verified before unpacking
pkg build curl        # build the recipe in /var/lib/pkg/repo locally instead
```

The repository defaults to

```
https://github.com/Miniposix-Linux-Distro/miniposix-core/releases/latest/download
```

and can be overridden with `PKG_URL`, for example to test a local `dist/`
directory (`PKG_URL=/path/to/dist`) or another mirror. `PKG_KEY` points at the
public key; `PKG_OFFLINE=1` skips the repository entirely (recipe builds only).

## Automation

`.github/workflows/packages.yml` runs every Monday and on demand:

1. checks out this repository and the `miniposix` build tree;
2. runs `scripts/core-components.sh update` there, so every pin and SHA-256 is
   resolved from upstream, and copies the refreshed recipes into `packages/`;
3. builds the musl cross toolchain (cached between runs) and then every recipe
   with `scripts/build-repo.sh`;
4. signs `dist/index` with the `PKG_SIGNING_KEY` secret and verifies the
   signature against `keys/miniposix-core.pub`;
5. replaces the `current` release with the new artifacts and commits the bumped
   recipes back to this repository.

Kernel, musl, limine and posixtestsuite are marked `manual` in the upstream
catalogue and are never bumped automatically.

## Signing key

The private key is **not** in this repository. It is stored only as the Actions
secret `PKG_SIGNING_KEY` (PEM, RSA-3072). To create a key pair:

```sh
openssl genrsa -out pkg-signing-key.pem 3072
openssl rsa -in pkg-signing-key.pem -pubout -out keys/miniposix-core.pub
```

Put the private key into *Settings → Secrets and variables → Actions →
New repository secret* as `PKG_SIGNING_KEY` and commit the public half. The same
public key must be shipped in the OS image at `/etc/pkg/miniposix-core.pub`;
`sites`/`make` pick it up from `rootfs-overlay/etc/pkg/`.

Rotating the key means replacing the secret, committing the new public key and
shipping a new image; old images keep verifying against the key they shipped
with and will refuse the new index, which is why the public key is distributed
both inside the release (`miniposix-core.pub`) and in the image.

## Building locally

```sh
git clone https://github.com/Miniposix-Linux-Distro/miniposix miniposix
sh miniposix/scripts/01-build-cross-toolchain.sh
PKG_SIGNING_KEY=$PWD/pkg-signing-key.pem sh scripts/build-repo.sh
```

The result is `dist/` with the same layout the release has, ready to be served
by a static HTTP server or used with `PKG_URL=<path>`.
