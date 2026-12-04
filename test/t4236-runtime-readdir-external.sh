#! /bin/sh -e
# Full dependency tracking does not opt in external directory listings.

. ./tup.sh
check_no_windows
check_no_ldpreload 'directory listing dependencies require FUSE'

mkdir outside project
touch outside/first
cd project
tup init --force --no-sync
set_full_deps
cat > Tupfile <<'EOF'
: |> ls -1 ../outside > %o |> listing
EOF

update
printf 'first\n' | diff - listing
touch ../outside/second
update > .tup/run.log
grep 'No commands to execute' .tup/run.log
printf 'first\n' | diff - listing

eotup
