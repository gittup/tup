#! /bin/sh -e
# Runtime directory enumeration depends on names and types, not file contents.

. ./tup.sh
check_no_windows
check_no_ldpreload 'directory listing dependencies require FUSE'

mkdir entries
echo original > entries/first
cat > list.c <<'EOF'
#include <dirent.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
	DIR *dir = opendir("entries");
	struct dirent *entry;
	if(!dir)
		return 1;
	while((entry = readdir(dir)) != NULL) {
		if(strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
			printf("%s%s\n", entry->d_name, entry->d_type == DT_DIR ? "/" : "");
	}
	return closedir(dir) != 0;
}
EOF
cat > Tupfile <<'EOF'
: list.c |> gcc %f -o %o |> list
: list |> ./list | sort > %o |> listing
: |> if test -f entries/wanted; then echo present; else echo absent; fi > %o |> lookup
EOF

update
printf 'first\n' | diff - listing
printf 'absent\n' | diff - lookup

echo edited > entries/first
update > .tup/run.log
grep 'No commands to execute' .tup/run.log

# Atomic replacement leaves the visible name and type unchanged too.
echo replaced > replacement
mv replacement entries/first
update > .tup/run.log
grep 'No commands to execute' .tup/run.log

touch entries/second
tup parse
tup todo > .tup/todo.log
grep './list' .tup/todo.log
update > .tup/run.log
if grep 'entries/wanted' .tup/run.log; then
	echo 'A lookup of a specific path must not depend on unrelated entries' >&2
	exit 1
fi
printf 'first\nsecond\n' | diff - listing

mv entries/second entries/third
update
printf 'first\nthird\n' | diff - listing

rm entries/third
update
printf 'first\n' | diff - listing

rm entries/first
mkdir entries/first
update
printf 'first/\n' | diff - listing

touch entries/wanted
update
printf 'first/\nwanted\n' | diff - listing
printf 'present\n' | diff - lookup

update > .tup/run.log
grep 'No commands to execute' .tup/run.log

eotup
