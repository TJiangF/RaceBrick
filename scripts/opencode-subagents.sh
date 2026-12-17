#!/usr/bin/env bash
# 查看 RaceBrick orchestrator 主 session 下的子 agent session 与当前进度。
# 用法:
#   scripts/opencode-subagents.sh [parent-session-id] [--watch]
# 不传 parent-session-id 时：优先用 OPENCODE_SESSION_ID，否则取当前目录最新的顶层 session。
set -euo pipefail

WATCH=0
PARENT=""
for arg in "$@"; do
  case "$arg" in
    --watch|-w) WATCH=1 ;;
    -h|--help)
      sed -n '2,5p' "$0"
      exit 0
      ;;
    *) PARENT="$arg" ;;
  esac
done

api_get() {
  opencode api get "$1" 2>/dev/null || true
}

pick_parent() {
  local dir
  dir="$(pwd -P)"
  local sessions
  sessions="$(api_get "/api/session?limit=100")"
  printf '%s' "$sessions" | jq -r --arg dir "$dir" '
    [.data[]? | select(.location.directory == $dir)] | first | .id // empty
  '
}

render() {
  local parent="$1"
  if [[ -z "$parent" ]]; then
    echo "找不到当前目录的顶层 session。请传入主 session ID：scripts/opencode-subagents.sh <sessionID>" >&2
    return 1
  fi

  local pinfo ptitle active children count
  pinfo="$(api_get "/api/session/${parent}")"
  ptitle="$(printf '%s' "$pinfo" | jq -r '.data.title // "(unknown title)"')"
  active="$(api_get "/api/session/active")"
  children="$(api_get "/api/session?parentID=${parent}&limit=100")"
  count="$(printf '%s' "$children" | jq -r '.data | length' 2>/dev/null || echo 0)"

  echo "主 session: ${parent}  ${ptitle}"
  echo "子 session 数: ${count}"
  echo

  if [[ "$count" == "0" || -z "$count" ]]; then
    echo "还没有子 session。派发 subagent 后，它们会出现在这里。"
    return 0
  fi

  local id
  while IFS= read -r id; do
    [[ -z "$id" ]] && continue
    local info agent title running status updated cost
    info="$(api_get "/api/session/${id}")"
    agent="$(printf '%s' "$info" | jq -r '.data.agent // "?"')"
    title="$(printf '%s' "$info" | jq -r '.data.title // "(no title)"')"
    cost="$(printf '%s' "$info" | jq -r '.data.cost // 0 | (.*10000|round/10000)')"
    updated="$(printf '%s' "$info" | jq -r '.data.time.updated // 0 | (./1000 | localtime | strftime("%m-%d %H:%M:%S"))' 2>/dev/null || echo "?")"
    running="$(printf '%s' "$active" | jq -r --arg id "$id" '.data[$id].type // empty')"
    if [[ "$running" == "running" ]]; then status="RUNNING"; else status="idle"; fi

    echo "── [${status}] ${agent}  ${title}"
    echo "   session: ${id}  updated: ${updated}  cost: \$${cost}"

    local msg json
    json="$(api_get "/api/session/${id}/message?type=assistant&order=desc&limit=1")"
    # 最新一条 assistant 消息的最后一段文本
    local text
    text="$(printf '%s' "$json" | jq -r '
      [.data[0].content[]? | select(.type == "text") | .text] | last // empty
    ' 2>/dev/null || true)"
    # 最新一条 assistant 消息里最后执行的工具及状态
    local tool
    tool="$(printf '%s' "$json" | jq -r '
      [.data[0].content[]? | select(.type == "tool")]
      | last
      | if . == null then empty else
          (.name // "tool") + " [" + (.state.status // "?") + "]"
          + (if (.state.input.description // "") != "" then " — " + .state.input.description
             elif (.state.input.path // "") != "" then " — " + .state.input.path
             elif (.state.input.command // "") != "" then " — " + (.state.input.command | gsub("\n"; " ") | .[0:100])
             elif (.state.input.pattern // "") != "" then " — " + .state.input.pattern
             else "" end)
        end
    ' 2>/dev/null || true)"
    if [[ -n "$text" ]]; then
      echo "   最新文本: $(printf '%s' "$text" | tr '\n' ' ' | cut -c1-220)"
    fi
    if [[ -n "$tool" ]]; then
      echo "   最近工具: ${tool}"
    fi
    echo
  done < <(printf '%s' "$children" | jq -r '.data[].id')
}

if [[ -z "$PARENT" ]]; then
  PARENT="${OPENCODE_SESSION_ID:-$(pick_parent)}"
fi

if [[ "$WATCH" == "1" ]]; then
  while true; do
    clear 2>/dev/null || true
    render "$PARENT" || exit 1
    echo "(每 3 秒刷新，Ctrl+C 退出)"
    sleep 3
  done
else
  render "$PARENT"
fi
