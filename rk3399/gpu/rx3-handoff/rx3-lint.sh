#!/bin/sh
# rx3-lint.sh -- syntax gate for everything in this directory.
#
# Why this exists: rx3-watchdog.sh runs under /bin/sh (dash/busybox) with systemd Restart=always.
# A single bashism there does not fail loudly -- the watchdog dies every loop and systemd restarts
# it forever, and the symptom the user sees is "the stick never mounts" or "the wave never comes
# back", nowhere near the actual cause. `$((16#ff))` and `[[ ]]` are the two that have bitten us.
#
# Run before any deploy:  sh rx3-lint.sh
# Exit code is the number of files that failed, so it works as a CI gate.
cd "$(dirname "$0")" || exit 1
fail=0

for f in *.sh; do
  [ -f "$f" ] || continue
  [ "$f" = rx3-lint.sh ] && continue   # don't lint the linter: its own messages quote the patterns
  interp=$(head -1 "$f" | sed -n 's|^#!.*/\([a-z]*\)$|\1|p')
  case "$interp" in
    bash) checker="bash -n" ;;
    *)    checker="sh -n"   ;;   # no shebang -> assume the strict one
  esac
  if ! err=$($checker "$f" 2>&1); then
    echo "SYNTAX  $f ($checker)"
    echo "        $err"
    fail=$((fail+1))
    continue
  fi
  # bashisms that `sh -n` parses happily but dash rejects at runtime
  if [ "$interp" != bash ]; then
    if grep -vn '^[[:space:]]*#' "$f" | grep -n '\$((*[0-9][0-9]*#' >/dev/null 2>&1; then
      echo "BASHISM $f: base#number arithmetic -- dash/busybox has no base#; use 0x..."
      grep -vn '^[[:space:]]*#' "$f" | grep -n '\$((*[0-9][0-9]*#' | sed 's/^/        /'
      fail=$((fail+1))
    fi
    if grep -vn '^[[:space:]]*#' "$f" | grep -n '\[\[' >/dev/null 2>&1; then
      echo "BASHISM $f: [[ ]] is not POSIX sh"
      grep -vn '^[[:space:]]*#' "$f" | grep -n '\[\[' | sed 's/^/        /'
      fail=$((fail+1))
    fi
  fi
done

for f in *.py; do
  [ -f "$f" ] || continue
  if ! err=$(python3 -c "import ast,sys; ast.parse(open(sys.argv[1]).read())" "$f" 2>&1); then
    echo "SYNTAX  $f (python3)"
    echo "        $(echo "$err" | tail -2)"
    fail=$((fail+1))
  fi
done

# A process lookup that matches on the full command line can match the very command asking the
# question (an ssh invocation, or this script). `comm` truncates at 15 chars, so fb-present-atomic-wave
# must be matched as fb-present-atom; a python script needs pgrep -f with a [b]racket to avoid self-match.
for f in *.sh; do
  [ -f "$f" ] || continue
  [ "$f" = rx3-lint.sh ] && continue
  if grep -vn '^[[:space:]]*#' "$f" | grep -n 'pgrep -f [a-z]' | grep -v '\[' >/dev/null 2>&1; then
    echo "SELFMATCH $f: pgrep -f without a [b]racket can match the caller"
    grep -vn '^[[:space:]]*#' "$f" | grep -n 'pgrep -f [a-z]' | grep -v '\[' | sed 's/^/        /'
    fail=$((fail+1))
  fi
done

# Every module a script here imports must actually be here, or be importable from the system.
# Why: controller-bridge.py did `import flx6_auth` at startup while flx6_auth.py lived only in a
# different project tree. A fresh checkout therefore died with ImportError at the FLX6 handshake --
# which also means no audio card, since the handshake is what turns the FLX6's soundcard on. The
# deck looked bricked for a reason that was one missing file, and nothing flagged it.
#
# Scope: only what actually runs on the deck -- the .py files a shell script launches, plus the
# local modules those import. Host-side build tools (firmware_image.py and its pycdlib) are not
# deployed, so a missing third-party package there is a declared dependency, not a deploy crash.
# Build the shell-script list WITHOUT this file: rx3-lint.sh names .py files in its own comments,
# so grepping itself makes every mentioned script look like it is launched on the deck. That is the
# same self-match trap the SELFMATCH check below warns about, and it bit this check first.
sh_files=""
for s in *.sh; do
  [ -f "$s" ] || continue
  [ "$s" = rx3-lint.sh ] && continue
  sh_files="$sh_files $s"
done

runtime_py=""
for f in *.py; do
  [ -f "$f" ] || continue
  # shellcheck disable=SC2086
  grep -ql "$f" $sh_files 2>/dev/null && runtime_py="$runtime_py $f"
done
# Imports are read with the AST, not with sed, for one reason that matters: an import wrapped in
# `try: ... except ImportError:` is a DELIBERATE optional dependency with a fallback (firmware_image
# falls back to mkisofs when pycdlib is absent), while an unguarded one crashes the process. Text
# matching cannot tell those apart -- indentation does not either, since the flx6_auth import that
# broke the deck was indented inside an `if` and still fatal. Only the try/except does.
_imports() {   # $1 = file; prints top-level package names of UNGUARDED imports, one per line
  python3 - "$1" <<'PY' 2>/dev/null
import ast, sys
src = open(sys.argv[1]).read()
tree = ast.parse(src)
guarded = set()
for node in ast.walk(tree):
    if isinstance(node, ast.Try):
        catches = any(
            (h.type is None) or
            (isinstance(h.type, ast.Name) and h.type.id in ('ImportError', 'ModuleNotFoundError')) or
            (isinstance(h.type, ast.Tuple) and any(
                isinstance(e, ast.Name) and e.id in ('ImportError', 'ModuleNotFoundError')
                for e in h.type.elts))
            for h in node.handlers)
        if catches:
            for sub in node.body:
                for n in ast.walk(sub):
                    if isinstance(n, (ast.Import, ast.ImportFrom)):
                        guarded.add(id(n))
for node in ast.walk(tree):
    if id(node) in guarded:
        continue
    if isinstance(node, ast.Import):
        for a in node.names:
            print(a.name.split('.')[0])
    elif isinstance(node, ast.ImportFrom):
        if node.level == 0 and node.module:
            print(node.module.split('.')[0])
PY
}

for f in $runtime_py; do
  for m in $(_imports "$f" | sort -u); do
    case " $runtime_py " in *" $m.py "*) continue ;; esac
    [ -f "$m.py" ] && runtime_py="$runtime_py $m.py"
  done
done

for f in $runtime_py; do
  [ -f "$f" ] || continue
  for m in $(_imports "$f" | sort -u); do
    [ -n "$m" ] || continue
    [ -f "$m.py" ] && continue                           # ships next to us: fine
    python3 -c "import $m" >/dev/null 2>&1 && continue    # stdlib or installed: fine
    echo "IMPORT  $f: '$m' imported unguarded, but it is neither a file here nor installed"
    fail=$((fail+1))
  done
done

# Every C file that includes pi-controls.h must be built by build-ui.sh.
# Why: pi-controls.h owns the canvas layout AND the button table, and touch-bridge hit-tests the
# same table the presenters draw from. gpu-present.c -- the presenter actually in production -- was
# absent from build-ui.sh, so one layout edit would have shipped a presenter drawing the old table
# against a bridge testing the new one. That reads as dead buttons, not as a build mistake.
for f in *.c; do
  [ -f "$f" ] || continue
  grep -q '"pi-controls.h"' "$f" 2>/dev/null || grep -q '<pi-controls.h>' "$f" 2>/dev/null || continue
  case "$f" in *-probe.c) continue ;; esac        # standalone probes are not part of the UI
  if ! grep -q "$f" build-ui.sh 2>/dev/null; then
    echo "UNBUILT $f: includes pi-controls.h but build-ui.sh does not compile it"
    fail=$((fail+1))
  fi
done

if [ "$fail" = 0 ]; then echo "lint: clean"; else echo "lint: $fail problem(s)"; fi
exit "$fail"
