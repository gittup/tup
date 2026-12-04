#! /bin/sh -e
# Presentation and compile-db flags must not rebuild; execution flags must.
. ./tup.sh
check_no_windows shell

mkdir compile tests
echo ': |> echo compiled > %o |> output' > compile/Tupfile
echo source > tests/foo.c
cat > tests/Tupfile << 'HERE'
: foo.c |> cat %f > %o |> output
HERE
update

set_flags()
{
	cat > tests/Tupfile << HERE
: foo.c |> ^$1^ cat %f > %o |> output
HERE
}

expect_run()
{
	update > .tup/flag-update
	grep 'cat foo.c > output' .tup/flag-update
}

expect_no_run()
{
	update > .tup/flag-update
	grep 'No commands to execute' .tup/flag-update
}

# Streaming only changes how output is presented, including when parsed by a
# partial update that does not select this command.
set_flags s
update_partial compile
expect_no_run
echo source | diff - tests/output
set_flags ''
update_partial compile
expect_no_run

# ^j only controls whether tup compiledb exports the command.
set_flags sj
update_partial compile
compiledb
grep '"command": "cat foo.c > output"' compile_commands.json
expect_no_run
echo source | diff - tests/output

# Unknown flags must still be rejected during parsing even though the output
# exists and the other flags are presentation/database-only.
set_flags zsj
update_fail_msg "Unknown \\^-flag: 'z'"
set_flags sj
expect_no_run

# Every non-presentation flag is conservatively execution-affecting. In
# particular b/c change how a command runs, o changes output propagation, and
# t changes output lifetime.
set_flags bsj
expect_run
set_flags bcsj
expect_run
set_flags bcsoj
expect_run
set_flags bcsj
expect_run
set_flags bcsjt
expect_run
check_not_exist tests/output

eotup
