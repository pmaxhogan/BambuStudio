#!/usr/bin/env bash
# Merge an upstream version tag (stable or pre-release) into the current HEAD, for CI and for people.
#
#   onslicer/ci/merge-tag.sh v02.09.03.50
#
# Why not plain `git merge <tag>`: upstream cuts hotfix tags on release branches that
# never go back to master, so the next release conflicts with the previous one (always
# in version.inc, often in much more) even if the fork changed nothing. The fork's tree
# is "previous upstream tag + fork changes", so the correct merge base is that previous
# tag. With it, the only possible conflicts are with the fork's own changes.
#
# Exit codes: 0 = merged (or nothing to do), 1 = conflicts left in the work tree,
# resolve them and `git commit`, 2 = usage or environment error.
set -euo pipefail

die() { echo "merge-tag: $*" >&2; exit 2; }

[ $# -eq 1 ] || die "usage: $0 <upstream tag>"
tag=$1
[[ $tag =~ ^v[0-9]{2}\.[0-9]{2}\.[0-9]{2}\.[0-9]{2}$ ]] || die "not an upstream version tag: $tag"
git diff --quiet HEAD -- || die "the work tree has uncommitted changes"
theirs=$(git rev-parse --verify --quiet "refs/tags/$tag^{commit}") ||
  die "unknown tag $tag; run: git fetch upstream tag $tag"

if git merge-base --is-ancestor "$theirs" HEAD; then
  echo "merge-tag: $tag is already merged"
  exit 0
fi

# Tag parts are zero-padded, so a plain sort is a version sort.
base=$(git tag --merged HEAD --list 'v[0-9][0-9].[0-9][0-9].[0-9][0-9].[0-9][0-9]' | sort | tail -n 1)
[ -n "$base" ] || die "no upstream tag is merged into HEAD; fetch the upstream tags first"
echo "merge-tag: merging $tag, base $base"

msg="chore(sync): merge upstream $tag"
rc=0
out=$(git merge-tree --write-tree --merge-base="refs/tags/$base" HEAD "$theirs") || rc=$?
tree=$(head -n 1 <<< "$out")

case $rc in
  0)
    commit=$(git commit-tree "$tree" -p HEAD -p "$theirs" -m "$msg")
    git merge --quiet --ff-only "$commit"
    echo "merge-tag: clean merge $commit"
    ;;
  1)
    # Recreate the state that `git merge` leaves behind: conflict markers in the work
    # tree and unmerged index entries, so that git refuses to commit until each file is
    # resolved. The lines "<mode> <oid> <stage>\t<path>" are what --index-info reads.
    entries=$(sed -n '2,/^$/p' <<< "$out" | sed '/^$/d')
    paths=$(cut -f2 <<< "$entries" | sort -u)
    git read-tree -m -u HEAD "$tree"
    {
      sed "s/^/0 $(git hash-object --stdin < /dev/null | tr '0-9a-f' '0') 0$(printf '\t')/" <<< "$paths"
      echo "$entries"
    } | git update-index --index-info
    echo "$theirs" > "$(git rev-parse --git-path MERGE_HEAD)"
    echo "$msg" > "$(git rev-parse --git-path MERGE_MSG)"
    echo "merge-tag: conflicts in:"
    sed 's/^/  /' <<< "$paths"
    echo "merge-tag: fix the conflict markers in these files, then: git add -A && git commit"
    exit 1
    ;;
  *) die "git merge-tree failed ($rc)" ;;
esac
