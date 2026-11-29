#!/bin/bash
# Move the pins in upstream/ to the current tip of OPENWRT_BRANCH (and each
# feed's FEEDS_BRANCH, or remote HEAD when FEEDS_BRANCH is unset).
#
#   scripts/bump-upstream.sh
#
# Prints what changed; exits 0 with no change when already on that commit.
# In GitHub Actions it also sets the outputs "changed" and "release".
set -euo pipefail

TOP=$(cd "$(dirname "$0")/.." && pwd)
CONF=$TOP/upstream/openwrt.conf
FEEDS=$TOP/upstream/feeds.conf
. "$CONF"
FEEDS_BRANCH=${FEEDS_BRANCH:-}

old_commit=$OPENWRT_COMMIT
new_commit=$(git ls-remote "$OPENWRT_URL" "refs/heads/$OPENWRT_BRANCH" | awk '{print $1}')
[ -n "$new_commit" ] || { echo "could not resolve $OPENWRT_BRANCH on $OPENWRT_URL" >&2; exit 1; }
sed -i "s/^OPENWRT_COMMIT=.*/OPENWRT_COMMIT=$new_commit/" "$CONF"

old_feeds=$(cat "$FEEDS")
feed_ref=${FEEDS_BRANCH:+refs/heads/$FEEDS_BRANCH}
feed_ref=${feed_ref:-HEAD}
new_feeds=$(awk -v ref="$feed_ref" '
	/^src-git / {
		name = $2
		url = $3
		sub(/\^.*/, "", url)
		cmd = "git ls-remote " url " " ref " | awk \x27{print $1; exit}\x27"
		cmd | getline commit
		close(cmd)
		if (commit != "") { print "src-git " name " " url "^" commit; next }
	}
	{ print }
' "$FEEDS")
printf '%s\n' "$new_feeds" > "$FEEDS"

changed=false
if [ "$old_commit" != "$new_commit" ] || [ "$old_feeds" != "$new_feeds" ]; then
	changed=true
	echo "Upstream: $OPENWRT_BRANCH ($new_commit)"
	web_url=${OPENWRT_URL%.git}
	[ "$old_commit" = "$new_commit" ] ||
		echo "Tree: $web_url/compare/${old_commit:0:12}...${new_commit:0:12}"
	diff <(echo "$old_feeds" | grep '^src-git') <(echo "$new_feeds" | grep '^src-git') | sed -n 's/^> /Feed: /p' || true
else
	echo "Already on $new_commit"
fi

if [ -n "${GITHUB_OUTPUT:-}" ]; then
	echo "changed=$changed" >> "$GITHUB_OUTPUT"
	echo "release=${new_commit:0:12}" >> "$GITHUB_OUTPUT"
fi
