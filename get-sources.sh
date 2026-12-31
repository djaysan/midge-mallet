#!/usr/bin/env bash
# Fetches the two projects this port is built on, at the versions it was made for, and adds the port's few changes to them.
set -euo pipefail
cd "$(dirname "$0")"
get() {   # folder, commit
  [ ! -e "$1" ] || { echo "$1 is there already"; return; }
  git init -q "$1"
  git -C "$1" fetch -q --depth 1 "https://github.com/jeff-strutb/$1.git" "$2"
  git -C "$1" -c advice.detachedHead=false checkout -q FETCH_HEAD
  [ ! -f "port/$3" ] || git -C "$1" apply "../port/$3"
  echo "$1: ready"
}
get secretofmana 6559b3a0874cdf9296ee4afb67cadba6919d67a3 print.patch      # version 2.4
get nativeshvc 9f26b1e3eb14b49d5834fc88f583774237ef1b3d none               # version 6.41.4
