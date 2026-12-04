#! /bin/sh -e
# Upgrading must refresh existing commands and collect their directory reads.

. ./tup.sh
check_no_windows sqlite3 executable
check_no_ldpreload 'directory listing dependencies require FUSE'

mkdir entries
touch entries/first
cat > Tupfile <<'EOF'
: |> ls -1 entries > %o |> listing
EOF
update

sqlite3 .tup/db <<'EOF'
drop trigger delete_directory_read;
drop table directory_read;
update config set rval=19 where lval='db_version';
EOF
touch entries/second
update > .tup/upgrade-output
grep 'Updating tup database from version 19 to 20' .tup/upgrade-output
check_exist .tup/db_backup_19
printf 'first\nsecond\n' | diff - listing
sqlite3 .tup/db "select path from directory_read where path='entries'" | grep '^entries$'

# Once the command is deleted, future listing changes cannot dirty it.
echo '' > Tupfile
update
sqlite3 .tup/db 'select count(*) from directory_read' | grep '^0$'

eotup
