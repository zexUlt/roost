# roost shell integration, zsh. roostd starts zsh with ZDOTDIR pointing at this
# directory; this file puts the user's ZDOTDIR back, runs the user's .zshenv, and
# only then loads the hooks. Every file zsh reads after this one is the user's.
# Top level, not a function: what the user's .zshenv declares (typeset, traps,
# loop variables) must stay global, as it does without us.
_roost_dir=$ZDOTDIR
if [[ -n ${ROOST_ZSH_ZDOTDIR+x} ]]; then
    ZDOTDIR=$ROOST_ZSH_ZDOTDIR
else
    unset ZDOTDIR
fi
unset ROOST_ZSH_ZDOTDIR
{
    [[ -r ${ZDOTDIR:-$HOME}/.zshenv ]] && builtin source "${ZDOTDIR:-$HOME}/.zshenv"
} always {
    [[ -o interactive ]] && builtin source "$_roost_dir/roost-integration.zsh"
    unset _roost_dir
}
