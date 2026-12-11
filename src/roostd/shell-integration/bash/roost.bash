# roost shell integration, bash. roostd starts bash as `bash --rcfile <this file>`
# and takes -l off: bash reads the rcfile instead of ~/.bashrc, and nothing of
# the user's has run yet. This file reads what bash would have read (the login
# files for -l, ~/.bashrc without it) and loads the hooks after them.
if [[ -n ${ROOST_BASH_INJECT-} ]]; then
    _roost_inject=$ROOST_BASH_INJECT
    unset ROOST_BASH_INJECT
    if [[ $_roost_inject == login ]]; then
        [[ -r /etc/profile ]] && source /etc/profile
        for _roost_file in ~/.bash_profile ~/.bash_login ~/.profile; do
            if [[ -r $_roost_file ]]; then
                source "$_roost_file"
                break
            fi
        done
    elif [[ -r ~/.bashrc ]]; then
        source ~/.bashrc
    fi
    unset _roost_inject _roost_file
fi

# The rest only for an interactive shell, and once.
if [[ $- == *i* && -z ${_roost_loaded-} ]]; then
    _roost_loaded=1
    _roost_first=1

    # OSC 7 with the directory as a percent-encoded file:// URL.
    _roost_osc7() {
        local LC_ALL=C dir=$PWD out= c i
        for ((i = 0; i < ${#dir}; ++i)); do
            c=${dir:i:1}
            case $c in
            [-A-Za-z0-9/._~]) out+=$c ;;
            *)
                # bash 3.2 sign-extends the code of a byte above 127.
                printf -v c '%d' "'$c"
                printf -v c '%%%02X' $((c & 255))
                out+=$c
                ;;
            esac
        done
        printf '\e]7;file://%s%s\a' "${HOSTNAME-}" "$out"
    }

    _roost_precmd() {
        local ret=$?
        if ((_roost_first)); then
            _roost_first=0
        else
            printf '\e]133;D;%d\a' $ret
        fi
        _roost_osc7
        printf '\e]133;A\a'
        [[ $PS1 == *'133;B'* ]] || PS1+='\[\e]133;B\a\]'
        return $ret
    }

    if [[ $(declare -p PROMPT_COMMAND 2>/dev/null) == "declare -a"* ]]; then
        PROMPT_COMMAND=(_roost_precmd "${PROMPT_COMMAND[@]}")
    else
        PROMPT_COMMAND="_roost_precmd${PROMPT_COMMAND:+;$PROMPT_COMMAND}"
    fi
    # PS0 is printed after a command is read, before it runs: bash 4.4+.
    if ((BASH_VERSINFO[0] > 4 || (BASH_VERSINFO[0] == 4 && BASH_VERSINFO[1] >= 4))); then
        PS0+=$'\e]133;C\a'
    fi
fi
