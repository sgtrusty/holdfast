# bash completion for holdfast. The candidates come from `holdfast __complete`, so this file does not change with options.
# Installed as <datadir>/bash-completion/completions/holdfast; or: source completions/holdfast.bash

_holdfast() {
    # Bash splits words at '=', ':' and '@' ("--net", "=", "pasta"). Rebuild them from the line up to the cursor.
    local line=${COMP_LINE:0:COMP_POINT} cur="" i rest
    local -a words=()
    rest=$line
    for ((i = 0; i <= COMP_CWORD; i++)); do
        local w=${COMP_WORDS[i]} before
        before=${rest%%"$w"*}
        [[ -n $w ]] && rest=${rest#*"$w"}
        if ((i > 0)) && [[ -z $before && ${#words[@]} -gt 0 && ( -n $w || $i -lt $COMP_CWORD ) ]]; then
            words[${#words[@]}-1]+=$w                    # no blank in between: the same word
        elif ((i > 0)) && [[ -z $w && $line != *[[:space:]] ]]; then
            :                                            # an empty word right after '=' or ':': nothing new
        else
            words+=("$w")
        fi
    done
    cur=${words[${#words[@]}-1]}
    # A half-typed word after the cursor is not part of what is completed.
    if [[ -n $cur && $line != *"$cur" ]]; then
        while [[ -n $cur && $line != *"$cur" ]]; do cur=${cur%?}; done
        words[${#words[@]}-1]=$cur
    fi

    local text help mode=none prefix=""
    COMPREPLY=()
    while IFS=$'\t' read -r text help; do
        case $text in
            :files*) mode=files prefix=${text#:files }; prefix=${prefix#:files} ;;
            :dirs*) mode=dirs prefix=${text#:dirs }; prefix=${prefix#:dirs} ;;
            :command) mode=command ;;
            :none) ;;
            *) COMPREPLY+=("$text") ;;
        esac
    done < <("${words[0]/#\~/$HOME}" __complete "${words[@]:1}" 2>/dev/null)

    # What readline replaces is only the part after the last word break.
    local cut=${cur%"${cur##*[=:@]}"}
    [[ $COMP_WORDBREAKS == *@* ]] || cut=${cur%"${cur##*[=:]}"}
    COMPREPLY=("${COMPREPLY[@]#"$cut"}")
    case $mode in
        files | dirs)
            local flag=-f
            [[ $mode == dirs ]] && flag=-d
            compopt -o filenames 2>/dev/null
            local -a paths=()
            mapfile -t paths < <(compgen "$flag" -- "${cur#"$prefix"}")
            COMPREPLY+=("${paths[@]}")
            ;;
        command) compopt -o default 2>/dev/null ;;
    esac
    [[ ${#COMPREPLY[@]} -eq 1 && ${COMPREPLY[0]} == *= ]] && compopt -o nospace 2>/dev/null
    return 0
}
complete -F _holdfast holdfast
