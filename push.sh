#!/data/user/0/ai.antigem/files/usr/bin/bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$DIR"

BRANCH="$(git rev-parse --abbrev-ref HEAD)"
if [[ "$BRANCH" == "HEAD" ]]; then
    echo "Error: detached HEAD. Checkout a branch (e.g. main) before pushing." >&2
    exit 1
fi

MSG="${1:-Update typing maestro ($(date '+%Y-%m-%d %H:%M'))}"

git add -A

if git diff --cached -S "PRIVATE KEY-----" --name-only | grep -q .; then
    echo "Error: staged changes appear to contain a private key. Aborting and unstaging." >&2
    git reset -q
    exit 1
fi

if git diff --cached --quiet; then
    echo "No new local changes to commit."
else
    git commit -m "$MSG"
fi

git push -u origin "$BRANCH"
echo "Done: pushed '$BRANCH' to origin."
