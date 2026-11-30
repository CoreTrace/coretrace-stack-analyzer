#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Runs a command from a directory and leaves, in <out>, the cgroup of the scope it runs in
# (before the command) and the highest memory that scope was charged with (after it). To be run
# through limited.sh, which gives the command a scope of its own.
#   in-scope.sh <out> <directory> <command> [argument...]
set -uo pipefail

out=$1
cd "$2" || exit 125
shift 2
cgroup="/sys/fs/cgroup$(cut -d: -f3 /proc/self/cgroup)"
echo "${cgroup}" > "${out}/cgroup"
"$@"
status=$?
cat "${cgroup}/memory.peak" > "${out}/memory.peak"
exit "${status}"
