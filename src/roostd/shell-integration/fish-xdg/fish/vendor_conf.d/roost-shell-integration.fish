# roost shell integration, fish. roostd puts the directory above `fish` first in
# XDG_DATA_DIRS, and fish reads vendor_conf.d of every directory there before
# config.fish. The variable is put back here.
if set -q ROOST_FISH_XDG_DIR
    set -l ours $ROOST_FISH_XDG_DIR
    set -e ROOST_FISH_XDG_DIR
    # Take out only what roostd added: a conf.d snippet of the user that ran
    # before this one may have changed the variable. With no variable of the
    # user's, roostd added the two defaults as well.
    set -l drop $ours
    if set -q ROOST_FISH_XDG_UNSET
        set -e ROOST_FISH_XDG_UNSET
        set drop $ours /usr/local/share /usr/share
    end
    set -l rest
    for dir in (string split : -- $XDG_DATA_DIRS)
        set -l i (contains -i -- $dir $drop)
        if test -n "$i"
            set -e drop[$i]
        else
            set -a rest $dir
        end
    end
    if test (count $rest) -gt 0
        set -gx XDG_DATA_DIRS (string join : -- $rest)
    else
        set -e XDG_DATA_DIRS
    end
end

# fish 4 sends OSC 7 and OSC 133 itself.
if status is-interactive; and not set -q _roost_loaded
    set -g _roost_loaded 1
    set -l major (string split . -- $version)[1]
    if string match -qr '^\d+$' -- $major; and test $major -ge 4
        return
    end

    # OSC 7 with the directory as a percent-encoded file:// URL.
    function _roost_osc7
        printf '\e]7;file://%s%s\a' $hostname (string escape --style=url -- $PWD)
    end

    function _roost_cd --on-variable PWD
        _roost_osc7
    end

    function _roost_prompt --on-event fish_prompt
        _roost_osc7
        printf '\e]133;A\a'
    end

    function _roost_preexec --on-event fish_preexec
        printf '\e]133;C\a'
    end

    function _roost_postexec --on-event fish_postexec
        set -l last $status
        printf '\e]133;D;%s\a' $last
    end
end
