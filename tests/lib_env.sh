# SPDX-License-Identifier: MIT
# shellcheck shell=bash
#
# Traceability record for experiment scripts (audit M04). Source it after
# defining ROOT and say(). It prints what a reader needs to attribute a result
# to a build and a configuration: the full commit SHA (and whether the tree
# had uncommitted changes), kernel, tool versions and the build flags.
#   record_env [BUILD_FLAGS_TEXT]
record_env() {
  local sha dirty=""
  sha=$(git -C "$ROOT" rev-parse HEAD 2>/dev/null || echo unknown)
  if [ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no 2>/dev/null)" ]; then
    dirty="  (+ UNCOMMITTED CHANGES: not reproducible from this SHA)"
  fi
  say "git:    $sha$dirty"
  say "kernel: $(uname -srvm)"
  say "date:   $(date -u +%FT%TZ)"
  say "tools:  cc=$(${CC:-cc} --version 2>&1 | head -n 1); bash=${BASH_VERSION:-?}; python3=$(python3 --version 2>&1); mount=$(mount --version 2>&1 | head -n 1); timeout=$(timeout --version 2>&1 | head -n 1)"
  say "build:  ${1:-CFLAGS=\"-O2 -g\" (scripts build with make CFLAGS=\"-O2 -g\")}"
}
