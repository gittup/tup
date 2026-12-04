#! /bin/sh -e
# Runtime directory listings settle and remain correct across partial updates.

. ./tup.sh
check_no_windows
check_no_ldpreload 'directory listing dependencies require FUSE'

mkdir source A B own entries
echo first > source/first.txt
echo old > independent.txt
touch entries/base listing-input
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
: list |> ./list own | sort > %o |> own/listing
: foreach source/*.txt |> cp %f %o |> A/%B
: list A/first |> ./list A | sort > %o |> B/listing
: list listing-input |> cat listing-input > /dev/null && ./list entries | sort > %o |> entries-listing
: entries-listing |> cp %f %o |> entries-copy
: independent.txt |> cp %f %o |> independent.out
EOF

update

# Listing the directory containing the command's own output must be stable.
update > .tup/run.log
grep 'No commands to execute' .tup/run.log

# The partial update creates a new entry in A, but skips its listing consumer
# and an unrelated dirty input. Both must still be updated by the next full run.
echo second > source/second.txt
echo new > independent.txt
update_partial A
check_exist A/second
printf 'first\n' | diff - B/listing
printf 'old\n' | diff - independent.out

update
printf 'first\nsecond\n' | diff - B/listing
printf 'new\n' | diff - independent.out

# Observe a listing change in an update that skips this consumer. Once the
# listing returns to its last successful state, it must not stay dirty.
touch entries/temporary
update_partial independent.out > .tup/run.log
grep 'Partial update' .tup/run.log
rm entries/temporary
update > .tup/run.log
grep 'No commands to execute' .tup/run.log

# Matching the listing must not clear a changed-file dependency on the same rule.
touch entries/temporary
echo latest > listing-input
update_partial own/listing
rm entries/temporary
update > .tup/run.log
grep './list entries' .tup/run.log
printf 'base\n' | diff - entries-listing

# If the listing rule actually runs, a consumer pruned from the partial
# update must still see the resulting change on the next invocation.
touch entries/second
update_partial entries-listing
printf 'base\n' | diff - entries-copy
update
printf 'base\nsecond\n' | diff - entries-copy

eotup
