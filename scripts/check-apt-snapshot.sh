#!/usr/bin/env bash
# Fails unless apt used only snapshot.ubuntu.com/ubuntu/<ID> (qemu-build.yml runs it around the install).
#   check-apt-snapshot.sh lists <ID>             allowlist of /var/lib/apt/lists (LISTS=dir to override)
#   check-apt-snapshot.sh update-log <LOG> <ID>   the `apt-get update --snapshot` output fetched only from that snapshot
#   check-apt-snapshot.sh closure <PKGLIST>      prints the listed packages and their installed dependency closure
#   check-apt-snapshot.sh packages <PKGLIST> <ID>  each closure package has Installed == Candidate, and that
#                                                version has a source besides dpkg status (one apt-cache call)
#   check-apt-snapshot.sh pins <PKGLIST> <ID>     "pkg=version" of closure packages whose installed version is not the snapshot candidate
#   check-apt-snapshot.sh policy-ok              reads `apt-cache policy` text for any number of packages (self-test hook)
set -uo pipefail
# One definition of "snapshot candidate" for pins and policy-ok: the highest version in apt's version table that has a
# source besides dpkg status (the snapshot is the only source). It does not depend on apt's own Candidate, which a
# runner's apt preferences could point at the installed version. Prints "name<TAB>installed<TAB>snapshot-version"
# for each installed package; the last field is empty when no snapshot version exists.
policy_scan() {
  awk 'function fin() { if (seen && i != "" && i != "(none)") print name "\t" i "\t" sc }
       /^[^ ]/ { fin(); name = $1; sub(/:$/, "", name); seen = 1; i = sc = ""; cur = ""; next }
       /^  Installed:/ { i = $2 }
       $1 == "***" { cur = $2; next }
       /^ {5}[^ ]/ { cur = $1; next }
       /^ {8}[^ ]/ && cur != "" && $0 !~ /\/var\/lib\/dpkg\/status/ && sc == "" { sc = cur }
       END { fin() }'
}
# Prints "bad: <package>" per package not at its snapshot version; exits 1 if any fails or none is read.
policy_ok() {
  policy_scan | awk -F'\t' '{ n++ } $3 == "" || $2 != $3 { print "bad: " $1; bad = 1 } END { exit (bad || !n) }'
}
# Prints "pkg=version" for each package whose installed version is not the snapshot version (a runner image shipping a
# newer git from a PPA, say): installing those pins with --allow-downgrades brings them to the snapshot. A package
# the snapshot does not have fails loudly: it must never print less than policy_ok would reject.
policy_pins() {
  policy_scan | awk -F'\t' '$3 == "" { print "no snapshot version of " $1 > "/dev/stderr"; bad = 1; next } $2 != $3 { print $1 "=" $3 } END { exit bad }'
}
closure() {
  local out
  out=$(apt-cache depends --recurse --installed --no-recommends --no-suggests --no-conflicts --no-breaks --no-replaces --no-enhances $(cat "${1:?PKGLIST}")) \
    || { echo "apt-cache depends failed" >&2; return 1; }
  # Alternatives (make | make-guile) and virtual names appear in the walk too: keep only packages dpkg has installed,
  # or installing the closure asks for both of two conflicting alternatives.
  grep -E '^[a-z0-9]' <<<"$out" | sort -u | xargs -r "${DPKG_QUERY:-dpkg-query}" -W -f='${db:Status-Abbrev}\t${Package}\n' 2>/dev/null | awk -F'\t' '$1 ~ /^ii/ { print $2 }'
}
case ${1:-} in
  lists)
    # With `Snapshot: enable` apt keeps the list files under the original source name (archive.ubuntu.com_...);
    # update-log proves the snapshot was used. Only names our own ubuntu.sources can produce are accepted.
    id=${2:?ID}; bad=0; d=${LISTS:-/var/lib/apt/lists}
    for f in $(ls -A "$d"); do
      case $f in
        lock|partial|auxfiles|snapshot.ubuntu.com_ubuntu_"${id}"_*) ;;
        archive.ubuntu.com_ubuntu_dists_noble_*|archive.ubuntu.com_ubuntu_dists_noble-updates_*|archive.ubuntu.com_ubuntu_dists_noble-backports_*|archive.ubuntu.com_ubuntu_dists_noble-security_*) ;;
        *) echo "unexpected apt list: $f"; bad=1 ;;
      esac
    done
    [[ -e $d/archive.ubuntu.com_ubuntu_dists_noble_InRelease || -e $d/snapshot.ubuntu.com_ubuntu_${id}_dists_noble_InRelease ]] || { echo "no noble InRelease list"; bad=1; }
    exit $bad ;;
  update-log)
    # Every Get:/Hit: URL is archive.ubuntu.com/ubuntu (apt's display name of the source) or this snapshot; each
    # archive line has a snapshot line (the real fetch), so there are no more archive lines than snapshot lines.
    log=${2:?LOG}; id=${3:?ID}
    awk -v id="$id" '
      /^(Err:[0-9]+ |E: |W: Failed)/ { print "apt reported a failure: " $0; bad = 1 }   # a source that failed to fetch
      /^(Get|Hit):[0-9]+ / {
        u = $2
        if (u == "http://archive.ubuntu.com/ubuntu") a++
        else if (u == "https://snapshot.ubuntu.com/ubuntu/" id) s++
        else { print "unexpected source: " $0; bad = 1 }
      }
      END { if (!s) { print "no Get/Hit line from https://snapshot.ubuntu.com/ubuntu/" id; bad = 1 }
            if (a > s) { print "more archive.ubuntu.com lines (" a ") than snapshot lines (" s ")"; bad = 1 }
            exit bad }' "$log" ;;
  closure) closure "${2:-}" ;;
  packages)
    id=${3:?ID}
    out=$(closure "${2:?PKGLIST}") || exit 1
    mapfile -t all <<<"$out"
    [[ -n $out ]] || { echo "no packages found"; exit 1; }
    apt-cache -o APT::Snapshot="$id" policy "${all[@]}" | policy_ok || { echo "packages above are not at their snapshot candidate version" >&2; exit 1; } ;;
  pins)
    id=${3:?ID}
    out=$(closure "${2:?PKGLIST}") || exit 1
    mapfile -t all <<<"$out"
    apt-cache -o APT::Snapshot="$id" policy "${all[@]}" | policy_pins ;;
  policy-pins) policy_pins ;;
  policy-ok) policy_ok ;;
  *) echo "usage: check-apt-snapshot.sh lists ID | closure PKGLIST | packages PKGLIST ID" >&2; exit 2 ;;
esac
