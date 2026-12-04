#!/bin/bash
# Copies what a RapidsSE node needs at run time from this checkout to another directory or host,
# so that a second node has its own files (generated query libraries, logs) as a second machine has.
#
#   node_copy.sh <destination dir>                 a second copy on this host
#   node_copy.sh <destination dir> <ssh target>    onto another host (rsync over ssh)
#
# The binary is copied, not rebuilt: every node of a cluster has to run the same build.
set -euo pipefail
SRC=${NODE_COPY_SRC:-$(cd "$(dirname "$0")/../../.." && pwd)}   # NODE_COPY_SRC: copy another tree than this one
DST=$1
HOST=${2:-}
# bin: the node and its libraries; commands: the command dictionary; src: the code fragments and
# headers the generated query code is made from; shell: the client; queryLibs: emptied below
ITEMS=
for i in bin commands src shell queryLibs; do [ -e "$SRC/$i" ] && ITEMS="$ITEMS $i"; done   # queryLibs: made by the first query
if [ -n "$HOST" ]; then
  ssh -o StrictHostKeyChecking=no "$HOST" "mkdir -p '$DST'"
  ( cd "$SRC" && tar cf - --exclude='*.o' --exclude='queryLibs/cache/*' --exclude='queryLibs/bin/*' --exclude='queryLibs/src/*' $ITEMS ) \
    | ssh -o StrictHostKeyChecking=no "$HOST" "tar xf - -C '$DST'"
else
  mkdir -p "$DST"
  ( cd "$SRC" && tar cf - --exclude='*.o' --exclude='queryLibs/cache/*' --exclude='queryLibs/bin/*' --exclude='queryLibs/src/*' $ITEMS ) \
    | tar xf - -C "$DST"
fi
echo "node files copied to ${HOST:+$HOST:}$DST"
