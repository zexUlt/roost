# roost shell integration, fish. roostd puts the directory above `fish` first in
# XDG_DATA_DIRS, and fish reads vendor_conf.d of every directory there before
# config.fish. The variable is put back here.
if set -q ROOST_FISH_XDG_DIR
    set -l ours $ROOST_FISH_XDG_DIR
    set -e ROOST_FISH_XDG_DIR
    if set -q ROOST_FISH_XDG_UNSET
        # The user had no XDG_DATA_DIRS; roostd added the two defaults.
        set -e ROOST_FISH_XDG_UNSET
        set -e XDG_DATA_DIRS
    else
        set -l rest
        for dir in (string split : -- $XDG_DATA_DIRS)
            test "$dir" != "$ours"; and set -a rest $dir
        end
        set -gx XDG_DATA_DIRS (string join : -- $rest)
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
