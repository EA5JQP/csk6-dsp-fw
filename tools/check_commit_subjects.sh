#!/bin/bash
# SPDX-FileCopyrightText: 2026 Ryan Turner
# SPDX-License-Identifier: GPL-3.0-or-later
# Check that every commit in BASE..HEAD (merges aside) has a Conventional
# Commits subject, which release-please reads to version and describe the next
# release (README, "Commit messages"):
#
#   type(area): summary      type is one of TYPES below, (area) is optional,
#   type(area)!: summary     ! marks a breaking change
#
#   tools/check_commit_subjects.sh origin/main HEAD

set -euo pipefail

[ $# -eq 2 ] || { echo "usage: $0 BASE HEAD"; exit 2; }

TYPES='feat|fix|perf|revert|build|docs|ci|refactor|test|style|chore'
PATTERN="^($TYPES)(\([a-z0-9_./-]+\))?!?: [^ ]"

bad=0
while IFS=' ' read -r sha subject; do
    if [[ ! $subject =~ $PATTERN ]]; then
        echo "::error::${sha:0:12} \"$subject\" is not type(area): summary with type one of ${TYPES//|/, }"
        bad=1
    fi
done < <(git log --no-merges --format='%H %s' "$1..$2")

if [ "$bad" -eq 0 ]; then
    echo "All commit subjects in $1..$2 are Conventional Commits."
fi
exit "$bad"
