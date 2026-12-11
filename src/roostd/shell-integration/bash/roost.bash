# roost shell integration, bash 4 and newer. roostd starts bash as
# `bash --posix [-l]` with ENV pointing at this file: in POSIX mode an
# interactive bash reads ENV and nothing else, and the shell stays a login shell
# when it is one (shopt login_shell, logout, ~/.bash_logout). This file turns
# POSIX mode off, puts ENV back, reads the files bash would have read in that
# mode, and loads the hooks after them.
if [[ -n ${ROOST_BASH_INJECT-} ]]; then
    set +o posix
    # The option came in bash 4.4; 4.0-4.3 would print an error.
    shopt -u inherit_errexit 2>/dev/null
    [[ ${HISTFILE-} == ~/.sh_history ]] && HISTFILE=~/.bash_history
    [[ ${MAILCHECK-} == 600 ]] && MAILCHECK=60
    unset ROOST_BASH_INJECT POSIXLY_CORRECT
    if [[ -n ${ROOST_BASH_ENV+x} ]]; then
        ENV=$ROOST_BASH_ENV
    else
        unset ENV
    fi
    unset ROOST_BASH_ENV
    if shopt -q login_shell; then
        [[ -r /etc/profile ]] && source /etc/profile
        for _roost_file in ~/.bash_profile ~/.bash_login ~/.profile; do
            if [[ -r $_roost_file ]]; then
                source "$_roost_file"
                break
            fi
        done
    else
        # Where bash is built with a system bashrc (Debian, Ubuntu).
        [[ -r /etc/bash.bashrc ]] && source /etc/bash.bashrc
        [[ -r ~/.bashrc ]] && source ~/.bashrc
    fi
    unset _roost_file
fi

# The rest only for an interactive shell, and once.
if [[ $- == *i* && -z ${_roost_loaded-} ]]; then
    _roost_loaded=1
    # _roost_ran: a command has started since the last prompt, so a D mark is
    # due. PS0 (bash 4.4+) says so; without it every prompt after the first
    # counts.
    _roost_ran=0
    _roost_always=1
    # PS0 is printed after a command is read, before it runs: bash 4.4+.
    if ((BASH_VERSINFO[0] > 4 || (BASH_VERSINFO[0] == 4 && BASH_VERSINFO[1] >= 4))); then
        _roost_always=0
        _roost_nothing=
        # The offset is an arithmetic expression, run in this shell: it sets
        # the flag and expands to nothing.
        PS0+='${_roost_nothing:_roost_ran=1:0}'$'\e]133;C\a'
    fi

    # OSC 7 with the directory as a percent-encoded file:// URL.
    _roost_osc7() {
        local LC_ALL=C dir=$PWD out= c i
        for ((i = 0; i < ${#dir}; ++i)); do
            c=${dir:i:1}
            case $c in
            [-A-Za-z0-9/._~]) out+=$c ;;
            *)
                printf -v c '%d' "'$c"
                printf -v c '%%%02X' $((c & 255))
                out+=$c
                ;;
            esac
        done
        printf '\e]7;file://%s%s\a' "${HOSTNAME-}" "$out"
    }

    # First in PROMPT_COMMAND: the status of the command is still $?.
    _roost_precmd() {
        local ret=$?
        if ((_roost_ran)); then
            printf '\e]133;D;%d\a' $ret
        fi
        _roost_ran=$_roost_always
        _roost_osc7
        printf '\e]133;A\a'
        return $ret
    }

    # Last in PROMPT_COMMAND: after a PROMPT_COMMAND that builds PS1.
    _roost_mark_end() {
        local ret=$?
        [[ $PS1 == *'133;B'* ]] || PS1+='\[\e]133;B\a\]'
        return $ret
    }

    if [[ $(declare -p PROMPT_COMMAND 2>/dev/null) == "declare -a"* ]]; then
        PROMPT_COMMAND=(_roost_precmd "${PROMPT_COMMAND[@]}" _roost_mark_end)
    else
        _roost_nl=$'\n'
        PROMPT_COMMAND="_roost_precmd${PROMPT_COMMAND:+$_roost_nl$PROMPT_COMMAND}${_roost_nl}_roost_mark_end"
        unset _roost_nl
    fi
fi
