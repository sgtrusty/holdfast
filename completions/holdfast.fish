# fish completion for holdfast. The candidates come from `holdfast __complete`, so this file does not change with options.
# Installed as <datadir>/fish/vendor_completions.d/holdfast.fish

function __holdfast_complete
    set -l words (commandline -opc)
    set -l cur (commandline -ct)
    for line in ($words[1] __complete $words[2..-1] "$cur" 2>/dev/null)
        switch $line
            case ':files*'
                set -l prefix (string replace -r '^:files ?' '' -- $line)
                set -l typed (string sub -s (math (string length -- "$prefix") + 1) -- "$cur")
                for p in (__fish_complete_path "$typed")
                    echo "$prefix$p"
                end
            case ':dirs*'
                set -l prefix (string replace -r '^:dirs ?' '' -- $line)
                set -l typed (string sub -s (math (string length -- "$prefix") + 1) -- "$cur")
                for p in (__fish_complete_directories "$typed")
                    echo "$prefix$p"
                end
            case ':command'
                __fish_complete_path "$cur"
            case ':none'
            case '*'
                echo $line
        end
    end
end

complete -c holdfast -f -a '(__holdfast_complete)'
