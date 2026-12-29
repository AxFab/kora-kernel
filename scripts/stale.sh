#!/usr/bin/env bash
# scripts/stale.sh
#
# Remove the objects of the kernel and the drivers older than one of the headers.
# To source from the root of the repository, before `make ... NODEPS=y`: this
# option ignores the headers, and objects which don't agree on a structure crash.
# ------------------------------------------------------------------------------
NEWEST=""
while IFS= read -r file; do
    if [ -z "$NEWEST" ] || [ "$file" -nt "$NEWEST" ]; then
        NEWEST="$file"
    fi
done < <(find include arch drivers -name '*.h')

if [ -d obj ] && [ -n "$NEWEST" ]; then
    find obj -type f -name '*.o' ! -path 'obj/cli/*' ! -newer "$NEWEST" -exec rm -f {} +
fi
unset NEWEST
