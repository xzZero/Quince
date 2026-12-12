#!/usr/bin/env bash
# P8 Z1(a), dev script: a throw-away Ubuntu 24.04 cloud-image VM for the clean-system install test.
#   clean-ubuntu-vm.sh up <work dir> <ssh port 54222-54321>   overlay, NoCloud seed, key, boot, wait for ssh
#   clean-ubuntu-vm.sh ssh <work dir> [cmd...]                 run a command in the VM (user ubuntu)
#   clean-ubuntu-vm.sh scp <work dir> <file> [dest]            copy a file into the VM
#   clean-ubuntu-vm.sh down <work dir>                         stop QEMU and the seed server, delete <work dir>
# The seed is served by busybox httpd on 127.0.0.1 (no Python) and reached through the smbios serial
# (ds=nocloud;s=http://10.0.2.2:<port>/). QEMU: QUINCE_VM_QEMU (default ~/Working_2/.quince-dev/toolchains/reims/bin).
# Environment: QUINCE_UBUNTU_IMG (default ~/Working_2/.quince-dev/cache/ubuntu/ubuntu-24.04-server-cloudimg-amd64.img).
set -euo pipefail
QD=$HOME/Working_2/.quince-dev
IMG=${QUINCE_UBUNTU_IMG:-$QD/cache/ubuntu/ubuntu-24.04-server-cloudimg-amd64.img}
QBIN=${QUINCE_VM_QEMU:-$QD/toolchains/reims/bin}
die() { echo "clean-ubuntu-vm: $*" >&2; exit 1; }
cmd=${1:-}; w=${2:-}
[[ -n $cmd && $w == "$QD"/tmp/* ]] || die "usage: up|ssh|scp|down <work dir under $QD/tmp> ..."
sshv() { ssh -i "$w/key" -p "$(cat "$w/port")" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR \
  -o ConnectTimeout=5 ubuntu@127.0.0.1 "$@"; }
case $cmd in
up)
  port=${3:?ssh port}; [[ $port =~ ^[0-9]+$ ]] && (( port >= 54222 && port <= 54321 )) || die "ssh port must be in 54222-54321"
  [[ ! -e $w ]] || die "$w exists"
  mkdir -p "$w/seed" && chmod 700 "$w" && echo "$port" >"$w/port"
  ssh-keygen -q -t ed25519 -N '' -C quince-z1 -f "$w/key"
  "$QBIN/qemu-img" create -q -f qcow2 -F qcow2 -b "$IMG" "$w/disk.qcow2" 20G
  printf 'instance-id: quince-z1\nlocal-hostname: quince-z1\n' >"$w/seed/meta-data"
  printf '#cloud-config\nssh_pwauth: false\nusers:\n  - name: ubuntu\n    sudo: ALL=(ALL) NOPASSWD:ALL\n    shell: /bin/bash\n    ssh_authorized_keys:\n      - %s\n' \
    "$(cat "$w/key.pub")" >"$w/seed/user-data"
  : >"$w/seed/vendor-data"
  hp=$((port + 1000))   # the seed server's port
  busybox httpd -p "127.0.0.1:$hp" -h "$w/seed"
  pgrep -f "busybox httpd -p 127.0.0.1:$hp" >"$w/httpd.pid"
  "$QBIN/qemu-system-x86_64" -machine q35 -accel kvm -cpu host -m 8G -smp 2 -display none -daemonize -pidfile "$w/qemu.pid" \
    -drive "file=$w/disk.qcow2,if=virtio" -nic "user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:$port-:22" \
    -smbios "type=1,serial=ds=nocloud;s=http://10.0.2.2:$hp/" -serial "file:$w/serial.log"
  for _ in $(seq 1 120); do sshv true 2>/dev/null && { echo "up: ssh on 127.0.0.1:$port"; exit 0; }; sleep 3; done
  die "no ssh after 6 min (see $w/serial.log)" ;;
ssh) shift 2; sshv "$@" ;;
scp) scp -q -i "$w/key" -P "$(cat "$w/port")" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR \
       "${3:?file}" "ubuntu@127.0.0.1:${4:-}" ;;
down)
  [[ -d $w ]] || exit 0
  if [[ -s $w/qemu.pid ]]; then   # QEMU holds the overlay open: it must be gone before the rm
    q=$(cat "$w/qemu.pid"); kill "$q" 2>/dev/null || true
    for _ in $(seq 1 30); do kill -0 "$q" 2>/dev/null || break; sleep 1; done
    kill -9 "$q" 2>/dev/null || true
  fi
  [[ -s $w/httpd.pid ]] && kill $(cat "$w/httpd.pid") 2>/dev/null || true
  rm -rf "$w" ;;
*) die "unknown command $cmd" ;;
esac
