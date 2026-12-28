#!/usr/bin/env bash
# Formats, builds, tests and lints. Run from anywhere in Git Bash.
#
# usage: tools/port/check.sh [-r] file...
#   -r  reconfigure first (needed after adding, moving or renaming a source file)
#   MAXERR=<n> limits the number of diagnostics printed (default 60)
#
# Runs clang-format -i on the files it is given. Prints nothing but the test summary and
# TIDY_DONE when everything is clean.
cd "$(dirname "$0")/../.." || exit 1
reconf=0
while [[ "$1" == -* ]]; do
  [[ "$1" == "-r" ]] && reconf=1
  shift
done
[[ $# -gt 0 ]] && clang-format -i "$@"
if [[ $reconf == 1 ]]; then
  cmake --preset dev >/dev/null || { echo CONFIGURE_FAILED; cmake --preset dev 2>&1 | tail -15; exit 1; }
fi
cmake --build --preset dev 2>&1 | grep -E 'error|warning: |FAILED|undefined|ld:' | head -"${MAXERR:-30}"
ctest --preset dev 2>&1 | grep -E 'tests passed|Failed|\*\*\*'
for f in "$@"; do
  # Only diagnostics with a file position. The path may have spaces: findings in a standard header
  # are errors too.
  clang-tidy -p build "$f" 2>&1 | grep -E "^[^ ].*:[0-9]+:[0-9]+: (error|warning)" \
    | sed -E 's/,-warnings-as-errors//'
done | sort -u | head -"${MAXERR:-60}"
echo TIDY_DONE
