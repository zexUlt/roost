# roost shell integration, zsh: OSC 7 (working directory) and OSC 133 (prompt
# marks A, B, C, D). Loaded by .zshenv in this directory.

typeset -gi _roost_ran=0 _roost_first=1

# OSC 7 with the directory as a percent-encoded file:// URL.
_roost_osc7() {
    emulate -L zsh
    local LC_ALL=C dir=$PWD out= c i
    for ((i = 1; i <= ${#dir}; ++i)); do
        c=${dir[i]}
        if [[ $c == [-A-Za-z0-9/._~] ]]; then
            out+=$c
        else
            printf -v c '%%%02X' "'$c"
            out+=$c
        fi
    done
    printf '\e]7;file://%s%s\e\\' "$HOST" "$out"
}

_roost_preexec() {
    _roost_ran=1
    printf '\e]133;C\a'
}

_roost_precmd() {
    local ret=$?
    if ((_roost_ran)); then
        printf '\e]133;D;%d\a' $ret
        _roost_ran=0
    fi
    if ((_roost_first)); then
        _roost_first=0
        # The user's rc has added its hooks by now: run after them, so that a
        # prompt they build is the one that gets the mark.
        precmd_functions=(${precmd_functions:#_roost_precmd} _roost_precmd)
    fi
    _roost_osc7
    printf '\e]133;A\a'
    [[ $PS1 == *']133;B'* ]] || PS1+=$'%{\e]133;B\a%}'
    return $ret
}

precmd_functions+=(_roost_precmd)
preexec_functions+=(_roost_preexec)
chpwd_functions+=(_roost_osc7)
