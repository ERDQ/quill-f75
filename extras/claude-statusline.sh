#!/bin/sh
# Claude Code status line: shows model + limits, and hands the rate limits to aulad (Aula F75 Max screen).
# aulad reads $XDG_RUNTIME_DIR/claude-usage.json (5-hour and weekly window: used_percentage, resets_at).
in=$(cat)
dir=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
rl=$(printf '%s' "$in" | jq -c '{rate_limits} | select(.rate_limits != null)' 2>/dev/null)
if [ -n "$rl" ]; then
    tmp="$dir/.claude-usage.$$"
    printf '%s\n' "$rl" > "$tmp" && mv -f "$tmp" "$dir/claude-usage.json"
fi
printf '%s' "$in" | jq -r '
  [ (.model.display_name // "Claude"),
    (if .rate_limits.five_hour then "5s \(.rate_limits.five_hour.used_percentage | round)%" else empty end),
    (if .rate_limits.seven_day then "hafta \(.rate_limits.seven_day.used_percentage | round)%" else empty end)
  ] | join("  ·  ")' 2>/dev/null
