complete -c vix -f -n '__fish_use_subcommand' -a 'new init build run test dev fmt add remove update install publish upgrade plugin help'
complete -c vix -f -n '__fish_seen_subcommand_from plugin; and not __fish_seen_subcommand_from install update remove list' -a 'install update remove list'
complete -c vix -f -n '__fish_seen_subcommand_from plugin; and __fish_seen_subcommand_from install' -l branch -r
complete -c vix -f -n '__fish_seen_subcommand_from plugin; and __fish_seen_subcommand_from install' -l tag -r
complete -c vix -f -n '__fish_seen_subcommand_from plugin; and __fish_seen_subcommand_from install' -l commit -r
