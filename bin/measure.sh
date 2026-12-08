#!/bin/sh
# Measure the three budgets. Run as root (doas sh bin/measure.sh) 60 s after login
# with nothing open: PSS of other users' processes is readable only by root.
# Exits non-zero if a never-install package is present.
set -u
here=$(cd "$(dirname "$0")" && pwd)

echo "== idle memory (free -m, 'used'; target about 143 MB, acceptable 120-175)"
free -m | awk '/^Mem:/ { print $3 " MB used of " $2 " MB" }'

# Kernel threads are pid 2 and its children. This script and its children are left out.
procs=$(for d in /proc/[0-9]*; do
	pid=${d#/proc/}
	read -r stat <"$d/stat" 2>/dev/null || continue
	comm=${stat#*\(}
	comm=${comm%\)*}
	rest=${stat##*\) }
	set -- $rest # $2 is the parent pid
	[ "$pid" = 2 ] || [ "$2" = 2 ] || [ "$pid" = $$ ] || [ "$2" = $$ ] && continue
	pss=$(awk '/^Pss:/ { print $2 }' "$d/smaps_rollup" 2>/dev/null)
	echo "${pss:-0} $pid $comm"
done)

echo
echo "== resident processes, kernel threads excluded (target about 24)"
echo "$procs" | wc -l
echo "$procs" | awk '{ print $3 }' | sort | uniq -c | awk '{ printf "%s%s ", $2, ($1 > 1 ? "x" $1 : "") } END { print "" }'

echo
echo "== ten largest processes by PSS"
echo "$procs" | sort -rn | head -n 10 | awk '{ printf "%7.1f MB  %s (pid %s)\n", $1 / 1024, $3, $2 }'
[ "$(id -u)" -eq 0 ] || echo "(not root: PSS of other users' processes shows as 0)"

# Tells the compositor's own memory from the graphics driver's (libLLVM is Mesa's software renderer).
p=$(pgrep -x vola-wm | head -n 1)
if [ -n "$p" ] && [ -r "/proc/$p/smaps" ]; then
	echo
	echo "== vola-wm by mapped file, 1 MB and above"
	awk '/^[0-9a-f]+-[0-9a-f]+ / { f = $6 == "" ? "(not a file)" : $6 }
		/^Pss:/ { a[f] += $2 }
		END { for (k in a) if (a[k] >= 1024) printf "%7.1f MB  %s\n", a[k] / 1024, k }' "/proc/$p/smaps" | sort -rn
fi

echo
echo "== disk used by the system (target 1.1-1.4 GB)"
df -m / /boot 2>/dev/null | awk 'NR > 1 && !seen[$1]++ { sum += $3; printf "%s: %d MB\n", $6, $3 } END { print "total: " sum " MB" }'

echo
echo "== never-install packages"
installed=$(apk info 2>/dev/null)
found=
for n in $(sed 's/#.*//' "$here/../packages/never.list"); do
	echo "$installed" | grep -qx "$n" && found="$found $n"
done
if [ -n "$found" ]; then
	echo "PRESENT:$found"
	exit 1
fi
echo "none present"
