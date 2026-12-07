#!/bin/sh
# build-repo.sh - build the Miniposix binary package repository.
#
# Every recipe in packages/ is built once into a shared staging tree with the
# musl cross toolchain. The files a recipe installs are recorded, each package
# is published as <name>@<version>.tar.gz, and dist/index lists their hashes
# and is signed with PKG_SIGNING_KEY. Nothing unsigned is ever published.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
: "${MINIPOSIX:=${ROOT}/miniposix}"
: "${DIST:=${ROOT}/dist}"
: "${STAGING:=${ROOT}/build/staging}"
: "${WORK:=${ROOT}/build/work}"
: "${PKG_SIGNING_KEY:=}"
: "${PKG_PUBKEY:=${ROOT}/keys/miniposix-core.pub}"

export BUILD_DIR="${ROOT}/build"
: "${SRC_DIR:=${WORK}/src}"
export SRC_DIR
export LOG_DIR="${ROOT}/build/logs"
export ROOTFS="${STAGING}"
export TOOLCHAIN_DIR="${MINIPOSIX}/build/toolchain"

[ -f "${MINIPOSIX}/scripts/lib.sh" ] || {
    printf 'build-repo: ERROR: miniposix sources not found in %s (set MINIPOSIX)\n' "${MINIPOSIX}" >&2
    exit 1
}
# shellcheck disable=SC1091
. "${MINIPOSIX}/scripts/lib.sh"

require_cmd tar gzip xz sha256sum openssl awk sed comm

# Build order: libraries before the tools that link them. Packages whose
# upstream is a git checkout (sbase, ubase, nawk, sdhcp) or that have no
# versioned tarball are not published; they are part of the OS tree only.
: "${PACKAGES:=zlib xz zstd libressl fuse3 curl git libarchive util-linux \
e2fsprogs dosfstools gzip patch diffutils byacc dash bmake iproute2 \
mdevd s6 opendoas vis}"

[ -x "${TOOLCHAIN_DIR}/bin/${TARGET:-x86_64-linux-musl}-gcc" ] || die \
    "cross toolchain missing: ${TOOLCHAIN_DIR}/bin/${TARGET:-x86_64-linux-musl}-gcc (run miniposix/scripts/01-build-cross-toolchain.sh)"

# The kernel pin lives in the build script; read it so the repository and the
# OS image cannot drift apart.
: "${KERNEL_VERSION:=}"
: "${KERNEL_SHA256:=}"
if [ -z "${KERNEL_VERSION}" ] || [ -z "${KERNEL_SHA256}" ]; then
    KERNEL_VERSION=$(sed -n 's/.*KERNEL_VERSION:=\([0-9][0-9.]*\).*/\1/p' \
        "${MINIPOSIX}/scripts/02-build-kernel.sh" | head -n 1)
    KERNEL_SHA256=$(sed -n 's/.*KERNEL_SHA256:=\([0-9a-f]*\).*/\1/p' \
        "${MINIPOSIX}/scripts/02-build-kernel.sh" | head -n 1)
    KERNEL_MAJOR=$(sed -n 's/.*KERNEL_MAJOR:=\([0-9.]*x\).*/\1/p' \
        "${MINIPOSIX}/scripts/02-build-kernel.sh" | head -n 1)
fi
: "${KERNEL_MAJOR:=6.x}"
[ -n "${KERNEL_VERSION}" ] && [ -n "${KERNEL_SHA256}" ] || \
    die "cannot resolve the kernel pin for the header install"

# Some recipes name their source directory after a commit or a tag.
VIS_COMMIT=$(head -n 1 "${ROOT}/packages/vis/version" | awk '{print $1}')
export VIS_COMMIT

setup_cross_env
export CFLAGS="${CFLAGS:--Os -pipe}"
export LDFLAGS="${LDFLAGS:--static}"

package_version() {
    _pv="${ROOT}/packages/$1"
    [ -f "${_pv}/version" ] || return 1
    _v=$(head -n 1 "${_pv}/version" | awk '{print $1}')
    case "${_v}" in
        ''|git|optional) return 1 ;;
    esac
    printf '%s\n' "${_v}"
}

prepare_sources() {
    for _pkg in ${PACKAGES}; do
        _pdir="${ROOT}/packages/${_pkg}"
        [ -f "${_pdir}/sources" ] || die "${_pkg}: missing sources file"
        while IFS= read -r _line || [ -n "${_line}" ]; do
            case "${_line}" in ''|\#*) continue ;; esac
            _url=$(printf '%s\n' "${_line}" | awk '{print $1}')
            _out=$(printf '%s\n' "${_line}" | awk '{print $2}')
            case "${_url}" in
                git+*) die "${_pkg}: git sources cannot be published: ${_url}" ;;
            esac
            [ -n "${_out}" ] || _out=$(basename "${_url}")
            _sha=$(awk -v f="${_out}" '$2 == f { print $1 }' "${_pdir}/checksums")
            [ -n "${_sha}" ] || die "${_pkg}: no checksum for ${_out}"
            _tar="${SRC_DIR}/${_out}"
            fetch_verify "${_url}" "${_tar}" "${_sha}"
            # The tarball name rarely matches the extracted directory, and
            # several packages share one source tree, so extract once per
            # archive only when the archive has not been unpacked yet.
            _mark="${SRC_DIR}/.extracted-${_out}"
            if [ ! -f "${_mark}" ]; then
                extract_tar "${_tar}" "${SRC_DIR}"
                : >"${_mark}"
            fi
        done <"${_pdir}/sources"
    done
}

# util-linux needs <linux/openat2.h> and other packages may need more, so the
# staging prefix carries the kernel UAPI headers exactly like the OS rootfs.
install_kernel_headers() {
    _ktar="${SRC_DIR}/linux-${KERNEL_VERSION}.tar.xz"
    _kurl="https://cdn.kernel.org/pub/linux/kernel/v${KERNEL_MAJOR}/linux-${KERNEL_VERSION}.tar.xz"
    fetch_verify "${_kurl}" "${_ktar}" "${KERNEL_SHA256}"
    [ -d "${SRC_DIR}/linux-${KERNEL_VERSION}" ] || extract_tar "${_ktar}" "${SRC_DIR}"
    log "Installing kernel headers into the staging prefix"
    ensure_dir "${WORK}/kernel-headers"
    make -C "${SRC_DIR}/linux-${KERNEL_VERSION}" O="${WORK}/kernel-headers" \
        ARCH=x86_64 INSTALL_HDR_PATH="${STAGING}/usr" headers_install \
        >"${LOG_DIR}/kernel-headers.log" 2>&1 || die "kernel headers_install failed: see ${LOG_DIR}/kernel-headers.log"
}

staged_files() {
    (cd "${STAGING}" && find . -mindepth 1 \( -type f -o -type l \) | sed 's#^\./##' | LC_ALL=C sort)
}

build_one() {
    _n=$1
    _pdir="${ROOT}/packages/${_n}"
    _v=$(package_version "${_n}") || die "${_n}: no version to publish"
    _list="${WORK}/manifests/${_n}.list"
    staged_files >"${WORK}/before"
    log "Building ${_n} ${_v}"
    ( cd "${SRC_DIR}" && DESTDIR="${STAGING}" PKG_DIR="${_pdir}" PKG_NAME="${_n}" \
        PKG_VERSION="${_v}" sh "${_pdir}/build" ) >>"${LOG_DIR}/${_n}.log" 2>&1 || \
        die "${_n} failed: see ${LOG_DIR}/${_n}.log"
    staged_files >"${WORK}/after"
    LC_ALL=C comm -13 "${WORK}/before" "${WORK}/after" >"${_list}"
    [ -s "${_list}" ] || die "${_n} installed no files into the staging tree"
    # The OS ships no dynamic loader, so every ELF in the repository has to be
    # statically linked; a libtool build silently produces a dynamic binary
    # when it is only told "-static".
    _dyn=$(
    while IFS= read -r _f; do
        [ -f "${STAGING}/${_f}" ] || continue
        case "$(head -c 4 "${STAGING}/${_f}" 2>/dev/null | od -An -c | tr -d ' \n')" in
            *ELF*) file -L "${STAGING}/${_f}" | grep -q 'dynamically linked' && printf '%s\n' "${_f}" ;;
        esac
    done <"${_list}"
    exit 0
    )
    [ -z "${_dyn}" ] || die "${_n} installed dynamically linked binaries: ${_dyn}"
    tar -czf "${DIST}/${_n}@${_v}.tar.gz" -C "${STAGING}" --files-from "${_list}"
    printf '%s\t%s\n' "${_n}" "${_v}" >>"${WORK}/built.tsv"
    log "Packaged ${_n}@${_v} ($(wc -l <"${_list}") files)"
}

make_index() {
    _idx="${DIST}/index"
    {
        printf '# miniposix-core package index v1\n'
        printf '# name\tversion\tsha256\tsize\tfile\n'
        _sorted=$(tail -n +1 "${WORK}/built.tsv" | LC_ALL=C sort)
        printf '%s\n' "${_sorted}" | while IFS="$(printf '\t')" read -r _n _v; do
            _f="${_n}@${_v}.tar.gz"
            _sha=$(sha256sum "${DIST}/${_f}" | awk '{print $1}')
            _size=$(wc -c <"${DIST}/${_f}" | tr -d ' ')
            printf '%s\t%s\t%s\t%s\t%s\n' "${_n}" "${_v}" "${_sha}" "${_size}" "${_f}"
        done
    } >"${_idx}"
}

sign_index() {
    [ -n "${PKG_SIGNING_KEY}" ] || die "PKG_SIGNING_KEY is not set: refusing to publish an unsigned repository"
    [ -f "${PKG_SIGNING_KEY}" ] || die "signing key not found: ${PKG_SIGNING_KEY}"
    [ -f "${PKG_PUBKEY}" ] || die "public key not found: ${PKG_PUBKEY}"
    openssl dgst -sha256 -sign "${PKG_SIGNING_KEY}" -out "${DIST}/index.sig" "${DIST}/index"
    openssl dgst -sha256 -verify "${PKG_PUBKEY}" -signature "${DIST}/index.sig" "${DIST}/index"
    cp "${PKG_PUBKEY}" "${DIST}/miniposix-core.pub"
}

clean_dir "${BUILD_DIR}/work/manifests"
# Every run starts from an empty staging tree: a leftover file would hide the
# fact that a recipe installed it, and the manifest diff would come out empty.
clean_dir "${STAGING}"
ensure_dir "${DIST}" "${WORK}/manifests" "${SRC_DIR}" "${STAGING}" "${LOG_DIR}"
: >"${WORK}/built.tsv"
rm -f "${DIST}"/*.tar.gz "${DIST}/index" "${DIST}/index.sig"

prepare_sources
install_kernel_headers
for _pkg in ${PACKAGES}; do
    build_one "${_pkg}"
done

make_index
sign_index

log "Repository ready: ${DIST}"
log "  $(grep -vc '^#' "${DIST}/index") packages, $(du -sh "${DIST}" | awk '{print $1}')"
