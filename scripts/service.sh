#!/usr/bin/env bash
set -euo pipefail
api=http://127.0.0.1:${CONCENTRATE_PORT:-7079}/api/v1/ai
post() {
    local body=${2-'{}'}
    curl --noproxy '*' -sS --fail-with-body --no-buffer --json "$body" "$api/$1"
}
case ${1:-help} in
    start) exec "$(dirname "$0")/../build/concentrate" --port "${CONCENTRATE_PORT:-7079}" ;;
    status|tools) post "$1" | jq . ;;
    call)
        args=${3-'{}'}
        request=$(jq -n --arg name "${2:?Specify a tool}" --argjson args "$args" '{name:$name,arguments:$args}')
        post call "$request" | jq .
        ;;
    on|off)
        if [[ $1 == on ]]; then
            model=${2:-${QWEN_MODEL:-}}
            post load "$(jq -n --arg m "$model" 'if $m=="" then {} else {model:$m} end')" >/dev/null
        else
            post unload >/dev/null
        fi
        for i in {1..1800}; do
            state=$(post status)
            if jq -e '.active=="" and .queued==0 and (.unloading|not)' <<<"$state" >/dev/null; then
                jq '{status,loaded,model,context}' <<<"$state"
                jq -e --arg target "$1" '.loaded==($target=="on")' <<<"$state" >/dev/null
                exit 0
            fi
            sleep .1
        done
        echo "Model state change timed out" >&2
        exit 1
        ;;
    ask)
        shift
        model=${QWEN_MODEL:-}
        if [[ -z $model ]]; then model=$(post status | jq -r '.model // empty'); fi
        request=$(jq -n --arg q "${*:?Provide a question}" --arg m "$model" \
            '{agent:"general",prompt:$q,title:($q[:48])} + (if $m=="" then {} else {model:$m} end)')
        id=$(post new "$request" | jq -er '.id')
        post chat "$(jq --argjson id "$id" '.+{id:$id}' <<<"$request")" |
            jq -jr --unbuffered 'if .error then error(.error) else .delta // empty end'
        echo
        ;;
    *) echo "Usage: $0 start | status | on [absolute GGUF path] | off | tools | call NAME [JSON] | ask QUESTION" >&2
       exit 2 ;;
esac
