#!/bin/zsh
# A trial instance of Vurio on a throwaway catalogue (TODO.md, "Unattended
# run", rule 4 and container 0).
#
# The photographs come from the owner's exports folder, which is only read:
# everything is copied. The trial server and app run beside the owner's own
# and never open the owner's library: the app home is $VURIO_APP_HOME under
# the trial folder, and the pair is kept apart by VURIO_INSTANCE_GROUP.
#
#   scripts/trial.sh make  [name] [-n photos] [-r raws] [-d duplicates]
#   scripts/trial.sh start [name]      server and app, window placed
#   scripts/trial.sh stop  [name]
#   scripts/trial.sh serve [name]      the server alone (no app, no screen)
#   scripts/trial.sh call  [name] Service/Method ['{json}']
#                                      one call to the trial server, paired
#                                      as the app pairs; needs grpcurl
#   scripts/trial.sh shot  [name] [file.png]
#   scripts/trial.sh status [name]
#   scripts/trial.sh path  [name]      the trial folder
#   scripts/trial.sh coverage          what the exports set holds, as markdown
#   scripts/trial.sh click [name] x y [double]   a click at a window point
#   scripts/trial.sh tools             builds the drag and scroll helpers
#   scripts/trial.sh locked            exit 3 when the screen is locked, 4
#                                      when this session may not picture or
#                                      script the screen (no permission)
#
# The build used is this checkout's (dedup_server/build, swift_ui/.build).
set -u

REPO="$(cd "$(dirname "$0")/.." && pwd)"
SOURCE="${VURIO_TRIAL_SOURCE:-$HOME/Pictures/Vurio/exports}"
ROOT="${VURIO_TRIAL_ROOT:-$HOME/.vurio-trial}"
SERVER_BIN="$REPO/dedup_server/build/bin/media_dedup_server"
APP_BIN="$REPO/swift_ui/.build/out/Products/Debug/VURIO"
# Where the window is put and how large, in points (main display).
WIN_X=${VURIO_TRIAL_X:-40}; WIN_Y=${VURIO_TRIAL_Y:-60}
WIN_W=${VURIO_TRIAL_W:-1500}; WIN_H=${VURIO_TRIAL_H:-1000}

cmd="${1:-}"; [ $# -gt 0 ] && shift
name="run"
# A first argument that is not an option or a number is the trial's name.
if [ $# -gt 0 ] && [[ "$1" != -* ]] && [[ "$1" != <-> ]] && [[ "$1" != *.png ]] && [ "$cmd" != "coverage" ] && [ "$cmd" != "tools" ]; then name="$1"; shift; fi
T="$ROOT/$name"                 # the trial folder
HOME_DIR="$T/home"              # VURIO_APP_HOME
CAT="$HOME_DIR/catalogues/default"
GROUP="trial-$name"

say() { print -r -- "trial[$name]: $*"; }
die() { print -ru2 -- "trial[$name]: $1"; exit ${2:-1}; }

alive() { [ -f "$1" ] && kill -0 "$(cat "$1")" 2>/dev/null; }

server_start() {
  [ -x "$SERVER_BIN" ] || die "no server build at $SERVER_BIN"
  alive "$T/server.pid" && return 0
  mkdir -p "$HOME_DIR"
  [ -p "$T/stdin.fifo" ] || mkfifo "$T/stdin.fifo"
  # cwd must be dedup_server: the server reads config/config.yaml from there.
  ( cd "$REPO/dedup_server" &&
    VURIO_APP_HOME="$HOME_DIR" VURIO_INSTANCE_GROUP="$GROUP" \
      "$SERVER_BIN" --config config/config.yaml 0<>"$T/stdin.fifo" >>"$T/server.log" 2>&1 &
    echo $! > "$T/server.pid" )
  sleep 1
  alive "$T/server.pid" || die "the server did not start; see $T/server.log"
}

server_stop() {
  alive "$T/server.pid" || { rm -f "$T/server.pid"; return 0; }
  local pid; pid=$(cat "$T/server.pid")
  kill "$pid" 2>/dev/null
  for i in {1..20}; do kill -0 "$pid" 2>/dev/null || break; sleep 0.5; done
  # A paired server has been seen to ignore SIGTERM.
  kill -0 "$pid" 2>/dev/null && kill -9 "$pid" 2>/dev/null
  rm -f "$T/server.pid"
}

app_pid() { cat "$T/app.pid" 2>/dev/null; }

# True while the Mac's screen is locked. A locked screen hands out no
# window pictures and takes no clicks; only the owner can unlock it.
screen_locked() {
  ioreg -n Root -d1 -a 2>/dev/null | python3 -c '
import plistlib, sys
try:
    users = plistlib.loads(sys.stdin.buffer.read()).get("IOConsoleUsers", [])
    sys.exit(0 if any(u.get("CGSSessionScreenIsLocked") for u in users) else 1)
except Exception:
    sys.exit(1)'
}
# True when this session may not picture or script the screen although it
# is unlocked. macOS gives Screen Recording, Accessibility and Automation
# to the program that started the session: a session started by launchd
# (the hourly job) has none of them, where one started from the owner's
# terminal has the terminal's. Seen 2026-12-27: screencapture answers
# "could not create image from display" and a System Events call never
# returns. Only the owner can grant these.
within() { # within <seconds> <command...>: the command, ended when it takes longer
  local secs=$1; shift
  perl -e 'alarm shift; exec @ARGV' "$secs" "$@"
}
screen_blind() {
  local probe="${TMPDIR:-/tmp}/vurio-trial-probe-$$.png"
  within 10 screencapture -x -R0,0,8,8 "$probe" >/dev/null 2>&1
  local ok=$?; [ -s "$probe" ] || ok=1; rm -f "$probe"
  (( ok != 0 )) && return 0
  within 10 osascript -e 'tell application "System Events" to count of processes' >/dev/null 2>&1 || return 0
  return 1
}
need_screen() {
  screen_locked && die "the screen is locked: no screenshots or clicks until the owner unlocks it (exit 3)" 3
  screen_blind && die "this session may not picture or script the screen (Screen Recording, Accessibility, Automation): only the owner can grant that (exit 4)" 4
}

window() {  # runs an AppleScript line against the trial app's process
  within 15 osascript -e "tell application \"System Events\" to tell (first process whose unix id is $(app_pid)) to $1" 2>/dev/null
}

case "$cmd" in
make)
  photos=40; raws=0; dups=6
  while getopts "n:r:d:" o; do case $o in n) photos=$OPTARG;; r) raws=$OPTARG;; d) dups=$OPTARG;; esac; done
  [ -d "$SOURCE" ] || die "no source folder $SOURCE"
  alive "$T/server.pid" && die "a trial of this name is running; stop it first"
  # Only ever a folder this script made.
  if [ -e "$T" ]; then
    [ -f "$T/.vurio-trial" ] || die "$T exists and is not a trial folder"
    rm -rf "$T"
  fi
  mkdir -p "$T" && touch "$T/.vurio-trial"
  # The first start makes the default catalogue (it must be made empty).
  server_start
  for i in {1..120}; do [ -f "$CAT/catalogue.json" ] && break; sleep 0.5; done
  server_stop
  [ -f "$CAT/catalogue.json" ] || die "the server made no catalogue at $CAT; see $T/server.log"

  # An even spread over the sorted list, so the same call gives the same set.
  pick() { # pick <count> <files...>
    local want=$1; shift; local all=("$@"); local n=${#all}
    (( n == 0 || want <= 0 )) && return
    (( want > n )) && want=$n
    local i; for (( i = 0; i < want; i++ )); do print -r -- "${all[$(( i * n / want + 1 ))]}"; done
  }
  day_of() { # the capture day Spotlight knows, else the file's own date
    local d; d=$(mdls -raw -name kMDItemContentCreationDate "$1" 2>/dev/null | cut -c1-10)
    [[ "$d" == [0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9] ]] || d=$(date -r "$1" +%Y-%m-%d)
    print -r -- "$d"
  }
  put() { # put <source> [new name] [made from]: copy into its day's folder
    local from="${3:-$1}"
    local day; day=$(day_of "$from"); local dest="$CAT/vurio/$day"
    mkdir -p "$dest"
    cp -p "$1" "$dest/${2:-${1:t}}"
    print -r -- "${day}"$'\t'"${2:-${1:t}}"$'\t'"$from" >> "$T/photos.tsv"
  }
  print -r -- "day"$'\t'"name"$'\t'"copied from" > "$T/photos.tsv"
  jpegs=("$SOURCE"/*.(jpg|jpeg|JPG|JPEG)(N.on))
  chosen=("${(@f)$(pick $photos $jpegs)}")
  for f in $chosen; do put "$f"; done
  # Duplicates: for the first few, an exact copy under another name and a
  # smaller, re-compressed one (what a messaging app sends back).
  k=0
  for f in $chosen; do
    (( k >= dups )) && break; k=$(( k + 1 ))
    put "$f" "${f:t:r}-copy.${f:e}"
    tmp="$T/near-$k.jpg"
    sips -Z 1600 -s format jpeg -s formatOptions 70 "$f" --out "$tmp" >/dev/null 2>&1 &&
      { touch -r "$f" "$tmp"; put "$tmp" "${f:t:r}-small.jpg" "$f"; rm -f "$tmp"; }
  done
  if (( raws > 0 )); then
    rawfiles=("$SOURCE"/raw/*/*(N.on))
    for f in "${(@f)$(pick $raws $rawfiles)}"; do put "$f"; done
  fi
  say "catalogue at $CAT"
  say "$(( $(wc -l < "$T/photos.tsv") - 1 )) files over $(cut -f1 "$T/photos.tsv" | tail -n +2 | sort -u | wc -l | tr -d ' ') days (list: $T/photos.tsv)"
  ;;

start)
  [ -f "$CAT/catalogue.json" ] || die "no trial catalogue; run: scripts/trial.sh make $name"
  [ -x "$APP_BIN" ] || die "no app build at $APP_BIN"
  alive "$T/app.pid" && die "already running (pid $(app_pid))"
  # The app's preferences domain is shared with the owner's app: keep what
  # is there and put it back on stop.
  [ -f "$T/defaults.before.plist" ] || defaults export VURIO "$T/defaults.before.plist" 2>/dev/null
  # The app carries its export folder from these defaults into a new
  # catalogue. The owner's is their real exports folder, which the run may
  # only read: a trial exports into the trial instead. Both places are
  # set, the defaults (a new catalogue) and the catalogue (an old one).
  mkdir -p "$T/exports_out"
  defaults write VURIO exportFolder "$T/exports_out"
  if [ -f "$CAT/catalogue.db" ]; then
    sqlite3 "$CAT/catalogue.db" "update user_settings set value = json_set(value,'\$.folder','$T/exports_out') where key='export.settings'" 2>/dev/null
  fi
  server_start
  VURIO_INSTANCE_GROUP="$GROUP" "$APP_BIN" >>"$T/app.log" 2>&1 &
  echo $! > "$T/app.pid"
  if screen_locked; then
    # The pair still runs and can be checked from the server's side (its
    # log, the catalogue's database), but nothing of the window.
    sleep 3
    alive "$T/app.pid" || die "the app exited; see $T/app.log"
    say "server pid $(cat "$T/server.pid"), app pid $(app_pid)"
    say "THE SCREEN IS LOCKED: the window cannot be placed, pictured or clicked"
    exit 3
  fi
  if screen_blind; then
    sleep 3
    alive "$T/app.pid" || die "the app exited; see $T/app.log"
    say "server pid $(cat "$T/server.pid"), app pid $(app_pid)"
    say "NO PERMISSION TO PICTURE OR SCRIPT THE SCREEN: the window cannot be placed, pictured or clicked"
    exit 4
  fi
  for i in {1..60}; do
    [ "$(window 'count of windows')" -ge 1 ] 2>/dev/null && break
    alive "$T/app.pid" || die "the app exited; see $T/app.log"
    sleep 0.5
  done
  window "set position of window 1 to {$WIN_X, $WIN_Y}" >/dev/null
  window "set size of window 1 to {$WIN_W, $WIN_H}" >/dev/null
  window "set frontmost to true" >/dev/null
  say "server pid $(cat "$T/server.pid"), app pid $(app_pid), window at $WIN_X,$WIN_Y ${WIN_W}x$WIN_H"
  ;;

serve)
  # The server alone: what a session without the screen can still check.
  [ -f "$CAT/catalogue.json" ] || die "no trial catalogue; run: scripts/trial.sh make $name"
  mkdir -p "$T/exports_out"
  if [ -f "$CAT/catalogue.db" ]; then
    sqlite3 "$CAT/catalogue.db" "update user_settings set value = json_set(value,'\$.folder','$T/exports_out') where key='export.settings'" 2>/dev/null
  fi
  server_start
  say "server pid $(cat "$T/server.pid")"
  ;;

call)
  # One call over the server's own socket. The first call pairs (cookie,
  # and the version and commit the server was configured with) and keeps
  # a Session stream open, as the app does; `stop` ends it.
  alive "$T/server.pid" || die "the server is not running; run: scripts/trial.sh serve $name"
  command -v grpcurl >/dev/null || die "grpcurl is not installed"
  method="${1:-}"; [ -n "$method" ] || die "usage: scripts/trial.sh call [name] Service/Method ['{json}']"
  body="${2:-{\}}"
  inst="$HOME/.vurio/instances/$(cat "$T/server.pid")"
  sock="unix://$inst/grpc.sock"
  proto=(-import-path "$REPO/dedup_server/src/api" -proto dedup.proto)
  if ! alive "$T/session.pid" || [ ! -s "$T/session.token" ]; then
    for i in {1..120}; do [ -S "$inst/grpc.sock" ] && [ -f "$inst/grpc.cookie" ] && break; sleep 0.5; done
    [ -S "$inst/grpc.sock" ] || die "the server has no socket at $inst"
    vi="$REPO/dedup_server/generated/version_info.hpp"
    ver=$(sed -n 's/.*kVersion = "\(.*\)".*/\1/p' "$vi"); commit=$(sed -n 's/.*kCommit  = "\(.*\)".*/\1/p' "$vi")
    reply=$(grpcurl -plaintext -unix=true $proto -d "{\"cookie\":\"$(cat "$inst/grpc.cookie")\",\"client_version\":\"$ver\",\"client_commit\":\"$commit\",\"client_branch\":\"trial\"}" "$sock" vurio.dedup.SecurityService/Handshake 2>&1)
    token=$(print -r -- "$reply" | sed -n 's/.*"sessionToken": *"\(.*\)".*/\1/p')
    [ -n "$token" ] || die "pairing failed: $reply"
    print -r -- "$token" > "$T/session.token"
    grpcurl -plaintext -unix=true $proto -H "x-vurio-token: $token" -d '{"client_description":"trial.sh call"}' "$sock" vurio.dedup.SecurityService/Session >/dev/null 2>&1 &
    echo $! > "$T/session.pid"
    sleep 0.5
  fi
  [[ "$method" == *.*/* ]] || method="vurio.dedup.$method"
  grpcurl -plaintext -unix=true $proto -max-time "${VURIO_TRIAL_CALL_SECONDS:-600}" -H "x-vurio-token: $(cat "$T/session.token")" -d "$body" "$sock" "$method"
  ;;

stop)
  if alive "$T/session.pid"; then kill "$(cat "$T/session.pid")" 2>/dev/null; fi
  rm -f "$T/session.pid" "$T/session.token"
  if alive "$T/app.pid"; then
    kill "$(app_pid)" 2>/dev/null
    for i in {1..10}; do alive "$T/app.pid" || break; sleep 0.5; done
    alive "$T/app.pid" && kill -9 "$(app_pid)" 2>/dev/null
  fi
  rm -f "$T/app.pid"
  server_stop
  if [ -f "$T/defaults.before.plist" ]; then
    defaults import VURIO "$T/defaults.before.plist" 2>/dev/null && rm -f "$T/defaults.before.plist"
  fi
  say "stopped"
  ;;

locked)
  if screen_locked; then say "the screen is locked"; exit 3; fi
  if screen_blind; then say "the screen is unlocked, but this session may not picture or script it"; exit 4; fi
  say "the screen is unlocked"
  ;;

shot)
  alive "$T/app.pid" || die "not running"
  need_screen
  out="${1:-$T/shots/$(date +%Y%m%d-%H%M%S).png}"
  mkdir -p "${out:h}"
  # Wherever the window is now.
  pos=$(window 'get position of window 1'); size=$(window 'get size of window 1')
  [ -n "$pos" ] && [ -n "$size" ] || die "the app has no window"
  rect="${pos// /},${size// /}"
  screencapture -x -R"$rect" "$out" || die "screencapture failed"
  print -r -- "$out"
  ;;

status)
  if alive "$T/server.pid"; then say "server running (pid $(cat "$T/server.pid"))"; else say "server not running"; fi
  if alive "$T/app.pid"; then
    if screen_locked || screen_blind; then say "app running (pid $(app_pid)), window not readable"
    else say "app running (pid $(app_pid)), window $(window 'get position of window 1') $(window 'get size of window 1')"; fi
  else say "app not running"; fi
  [ -f "$T/photos.tsv" ] && say "$(( $(wc -l < "$T/photos.tsv") - 1 )) files in the catalogue"
  ;;

path)
  print -r -- "$T"
  ;;

tools)
  # The pointer helpers, compiled into the trial root: drag, scroll.
  mkdir -p "$ROOT/bin"
  for t in drag scroll; do
    swiftc -O "$REPO/scripts/trial_tools/$t.swift" -o "$ROOT/bin/$t" || die "could not build $t"
  done
  print -r -- "$ROOT/bin"
  ;;

click)
  # click <x> <y> [double]: a click at a point of the WINDOW (points from
  # its top left), so a script does not depend on where the window is.
  alive "$T/app.pid" || die "not running"
  need_screen
  pos=$(window 'get position of window 1'); [ -n "$pos" ] || die "the app has no window"
  wx=${pos%%,*}; wy=${pos##*, }
  x=$(( wx + ${1:?x} )); y=$(( wy + ${2:?y} ))
  window "set frontmost to true" >/dev/null
  if [ "${3:-}" = double ]; then cliclick "dc:$x,$y"; else cliclick "c:$x,$y"; fi
  ;;

coverage)
  # What the set holds, from Spotlight's metadata (no EXIF tool needed).
  python3 - "$SOURCE" <<'PY'
import collections, os, subprocess, sys
src = sys.argv[1]
files = []
for base, _, names in os.walk(src):
    for n in sorted(names):
        if n.startswith('.') or n.lower().endswith(('.tsv', '.txt')):
            continue
        files.append(os.path.join(base, n))
keys = ['kMDItemContentCreationDate', 'kMDItemAcquisitionMake', 'kMDItemAcquisitionModel', 'kMDItemLatitude',
        'kMDItemPixelWidth', 'kMDItemPixelHeight', 'kMDItemISOSpeed', 'kMDItemFocalLength', 'kMDItemLensModel']
keys.sort()  # mdls -raw prints the values in the names' alphabetical order, whatever order they were asked in
rows = []
for f in files:
    out = subprocess.run(['mdls', '-raw'] + sum((['-name', k] for k in keys), []) + [f], capture_output=True, text=True).stdout
    vals = [None if v in ('(null)', '') else v for v in out.split('\0')]
    vals += [None] * (len(keys) - len(vals))
    rows.append((f, dict(zip(keys, vals))))
def kind(f):
    return 'RAW ' + os.path.splitext(f)[1][1:].upper() if os.sep + 'raw' + os.sep in f else 'JPEG'
by_kind = collections.Counter(kind(f) for f, _ in rows)
size = sum(os.path.getsize(f) for f, _ in rows)
print(f"{len(rows)} files, {size / 1e6:.0f} MB: " + ', '.join(f"{n} {k}" for k, n in sorted(by_kind.items())) + '.\n')
def table(title, counter, head):
    print(f"**{title}**\n\n| {head} | Files |\n|---|---|")
    for k, n in sorted(counter.items(), key=lambda kv: (-kv[1], str(kv[0]))):
        print(f"| {k} | {n} |")
    print()
cam = collections.Counter()
for f, m in rows:
    cam[(' '.join(x for x in [m['kMDItemAcquisitionMake'], m['kMDItemAcquisitionModel']] if x) or 'not recorded') + ' (' + kind(f) + ')'] += 1
table('Cameras', cam, 'Camera')
years = collections.Counter((m['kMDItemContentCreationDate'] or '')[:4] or 'none' for _, m in rows)
table('Capture year', years, 'Year')
days = collections.Counter((m['kMDItemContentCreationDate'] or '')[:10] for _, m in rows)
print(f"Distinct capture days: {len(days)}; the fullest day has {max(days.values())} files.\n")
gps = sum(1 for _, m in rows if m['kMDItemLatitude'])
print(f"With GPS coordinates: {gps} of {len(rows)}.\n")
def mp(m):
    try:
        return int(m['kMDItemPixelWidth']) * int(m['kMDItemPixelHeight']) / 1e6
    except (TypeError, ValueError):
        return None
buckets = collections.Counter()
for _, m in rows:
    v = mp(m)
    buckets['not recorded' if v is None else 'under 6 MP' if v < 6 else '6 to 12 MP' if v < 12 else '12 to 24 MP' if v < 24 else '24 to 50 MP' if v < 50 else '50 MP and over'] += 1
table('Size', buckets, 'Pixels')
portrait = sum(1 for _, m in rows if (m['kMDItemPixelWidth'] or '0').isdigit() and (m['kMDItemPixelHeight'] or '0').isdigit() and int(m['kMDItemPixelHeight']) > int(m['kMDItemPixelWidth']))
print(f"Taller than wide: {portrait}. With ISO recorded: {sum(1 for _, m in rows if m['kMDItemISOSpeed'])}. With a lens named: {sum(1 for _, m in rows if m['kMDItemLensModel'])}.")
PY
  ;;

*)
  sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'
  exit 2
  ;;
esac
