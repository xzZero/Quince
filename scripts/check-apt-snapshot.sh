#!/usr/bin/env bash
# Fails unless apt used only snapshot.ubuntu.com/ubuntu/<ID> (qemu-build.yml runs it around the install).
#   check-apt-snapshot.sh lists <ID>             allowlist of /var/lib/apt/lists (LISTS=dir to override)
#   check-apt-snapshot.sh closure <PKGLIST>      prints the listed packages and their installed dependency closure
#   check-apt-snapshot.sh packages <PKGLIST> <ID>  each closure package has Installed == Candidate, and that
#                                                version has a source besides dpkg status (one apt-cache call)
#   check-apt-snapshot.sh policy-ok              reads `apt-cache policy` text for any number of packages (self-test hook)
set -uo pipefail
# Prints "bad: <package>" per failing package; exits 1 if any fails or none is read.
policy_ok() {
  awk 'function fin() { if (seen && !(i != "" && i != "(none)" && i == c && s)) { print "bad: " name; bad = 1 } }
       /^[^ ]/ { fin(); name = $1; sub(/:$/, "", name); seen = 1; i = c = ""; s = 0; b = 0; next }
       /^  Installed:/ { i = $2 } /^  Candidate:/ { c = $2 }
       $1 == "***" { b = 1; next }
       b && /^ {5}[^ ]/ { b = 0 }
       b && /^ {8}[^ ]/ && $0 !~ /\/var\/lib\/dpkg\/status/ { s = 1 }
       END { fin(); exit (bad || !seen) }'
}
closure() {
  local out
  out=$(apt-cache depends --recurse --installed --no-recommends --no-suggests --no-conflicts --no-breaks --no-replaces --no-enhances $(cat "${1:?PKGLIST}")) \
    || { echo "apt-cache depends failed" >&2; return 1; }
  grep -E '^[a-z0-9]' <<<"$out" | sort -u
}
case ${1:-} in
  lists)
    id=${2:?ID}; bad=0
    for f in $(ls -A "${LISTS:-/var/lib/apt/lists}"); do
      case $f in lock|partial|auxfiles|snapshot.ubuntu.com_ubuntu_"${id}"_*) ;; *) echo "unexpected apt list: $f"; bad=1 ;; esac
    done
    [[ -e ${LISTS:-/var/lib/apt/lists}/snapshot.ubuntu.com_ubuntu_${id}_dists_noble_InRelease ]] || { echo "no InRelease for snapshot $id"; bad=1; }
    exit $bad ;;
  closure) closure "${2:-}" ;;
  packages)
    id=${3:?ID}
    out=$(closure "${2:?PKGLIST}") || exit 1
    mapfile -t all <<<"$out"
    [[ -n $out ]] || { echo "no packages found"; exit 1; }
    apt-cache -o APT::Snapshot="$id" policy "${all[@]}" | policy_ok || { echo "packages above are not at their snapshot candidate version" >&2; exit 1; } ;;
  policy-ok) policy_ok ;;
  *) echo "usage: check-apt-snapshot.sh lists ID | closure PKGLIST | packages PKGLIST ID" >&2; exit 2 ;;
esac
