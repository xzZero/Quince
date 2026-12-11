#!/usr/bin/env bash
# Fails unless apt used only snapshot.ubuntu.com/ubuntu/<ID> (qemu-build.yml runs it after install).
#   check-apt-snapshot.sh lists <ID>             allowlist of /var/lib/apt/lists (LISTS=dir to override)
#   check-apt-snapshot.sh packages <PKGLIST> <ID>    each listed package and its installed dependency closure has
#                                                Installed == Candidate, and that version has a source besides dpkg status
#   check-apt-snapshot.sh policy-ok              reads one `apt-cache policy` text on stdin (self-test hook)
set -uo pipefail
policy_ok() {
  awk '/^  Installed:/{i=$2} /^  Candidate:/{c=$2}
       $1=="***"{b=1; next}
       b && /^ {5}[^ ]/{b=0}
       b && /^ {8}[^ ]/ && $0 !~ /\/var\/lib\/dpkg\/status/{s=1}
       END{exit !(i!="" && i!="(none)" && i==c && s)}'
}
case ${1:-} in
  lists)
    id=${2:?ID}; bad=0
    for f in $(ls -A "${LISTS:-/var/lib/apt/lists}"); do
      case $f in lock|partial|auxfiles|snapshot.ubuntu.com_ubuntu_"${id}"_*) ;; *) echo "unexpected apt list: $f"; bad=1 ;; esac
    done
    [[ -e ${LISTS:-/var/lib/apt/lists}/snapshot.ubuntu.com_ubuntu_${id}_dists_noble_InRelease ]] || { echo "no InRelease for snapshot $id"; bad=1; }
    exit $bad ;;
  packages)
    id=${3:?ID}
    bad=0
    mapfile -t all < <(apt-cache depends --recurse --installed --no-recommends --no-suggests --no-conflicts --no-breaks --no-replaces --no-enhances $(cat "${2:?PKGLIST}") | grep -E '^[a-z0-9]' | sort -u)
    (( ${#all[@]} )) || { echo "no packages found"; exit 1; }
    for p in "${all[@]}"; do
      apt-cache -o APT::Snapshot="$id" policy "$p" | policy_ok || { echo "not installed from the snapshot at its candidate version: $p"; bad=1; }
    done
    exit $bad ;;
  policy-ok) policy_ok ;;
  *) echo "usage: check-apt-snapshot.sh lists ID | packages PKGLIST" >&2; exit 2 ;;
esac
