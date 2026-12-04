#! /bin/sh -e
# Runtime directory listing dependencies honor rule-local regex exclusions.

. ./tup.sh
check_no_windows
check_no_ldpreload 'directory listing dependencies require FUSE'

mkdir entries
touch entries/first
cat > list.c <<'EOF'
#include <dirent.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
	DIR *dir = opendir(argc > 1 ? argv[1] : ".");
	struct dirent *entry;
	if(!dir)
		return 1;
	while((entry = readdir(dir)) != NULL) {
		if(strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
			printf("%s\n", entry->d_name);
	}
	return closedir(dir) != 0;
}
EOF
cat > Tupfile <<'EOF'
: list.c |> gcc %f -o %o |> list
: list |> ./list entries filtered | sort > %o |> filtered ^/entries/ignored$
: list |> ./list entries all | sort > %o |> all
EOF

update
printf 'first\n' | diff - filtered
printf 'first\n' | diff - all

# The matching name is ignored only by the filtered rule. The unfiltered rule
# observes it, while the filtered output remains unchanged.
touch entries/ignored
update > .tup/run.log
if grep 'entries filtered' .tup/run.log; then
	echo 'A matching excluded name must not dirty its listing consumer' >&2
	exit 1
fi
grep 'entries all' .tup/run.log
printf 'first\n' | diff - filtered
printf 'first\nignored\n' | diff - all

# Non-matching additions and removals are visible to both rules.
touch entries/visible
update > .tup/run.log
grep 'entries filtered' .tup/run.log
grep 'entries all' .tup/run.log
printf 'first\nignored\nvisible\n' | diff - filtered
printf 'first\nignored\nvisible\n' | diff - all

rm entries/visible
update > .tup/run.log
grep 'entries filtered' .tup/run.log
grep 'entries all' .tup/run.log
printf 'first\nignored\n' | diff - filtered
printf 'first\nignored\n' | diff - all

# An excluded removal is just as invisible to the filtered dependency.
rm entries/ignored
update > .tup/run.log
if grep 'entries filtered' .tup/run.log; then
	echo 'Removing an excluded name must not dirty its listing consumer' >&2
	exit 1
fi
grep 'entries all' .tup/run.log
touch entries/ignored
update

# Changing the rule-local exclusion must itself rerun that rule.
cat > Tupfile <<'EOF'
: list.c |> gcc %f -o %o |> list
: list |> ./list entries filtered | sort > %o |> filtered ^/entries/never$
: list |> ./list entries all | sort > %o |> all
EOF
update > .tup/run.log
grep 'entries filtered' .tup/run.log

eotup
