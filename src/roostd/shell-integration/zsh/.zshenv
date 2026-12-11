# roost shell integration, zsh. roostd starts zsh with ZDOTDIR pointing at this
# directory; this file puts the user's ZDOTDIR back, runs the user's .zshenv, and
# only then loads the hooks. Every file zsh reads after this one is the user's.
() {
    local dir=$ZDOTDIR
    if [[ -n ${ROOST_ZSH_ZDOTDIR+x} ]]; then
        ZDOTDIR=$ROOST_ZSH_ZDOTDIR
    else
        unset ZDOTDIR
    fi
    unset ROOST_ZSH_ZDOTDIR
    [[ -r ${ZDOTDIR:-$HOME}/.zshenv ]] && builtin source "${ZDOTDIR:-$HOME}/.zshenv"
    [[ -o interactive ]] && builtin source "$dir/roost-integration.zsh"
}
