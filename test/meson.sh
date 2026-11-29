# Sourced by the test and bench scripts that build gyr themselves:
# meson_build DIR sets DIR up with meson (or sets its options again) from
# the environment and builds it, quietly; on a failure it prints meson's
# and the compiler's output and returns non-zero. DIR then holds gyr, the
# unit tests (test_*), tools/'s programs and, where the bootstrap has two
# stages, gyr-c and test_fmt_c (meson.build).
#
# env: DEBUG=1           -O0 -g with AddressSanitizer and UBSan, GYR_DEBUG
#      COVERAGE=1        -O0 -g --coverage (test/coverage.sh)
#                        (neither: the release build, -O2, asserts on)
#      CC                the compiler; a directory set up with another is
#                        set up again from nothing
#      CFLAGS            more compiler flags
#      GYR_C_DECODER=1  keep the deferred log's decoder in C (-Ddecoder=c)
#      JOBS              compilers run at once (default: ninja's)

meson_build() {
	_mb_dir=$1
	if [ "${DEBUG:-0}" = 1 ]; then
		set -- -Ddebug=true -Doptimization=0 -Db_sanitize=address,undefined -Db_coverage=false -Ddebug_checks=auto
	elif [ "${COVERAGE:-0}" = 1 ]; then
		set -- -Ddebug=true -Doptimization=0 -Db_sanitize=none -Db_coverage=true -Ddebug_checks=disabled
	else
		set -- -Ddebug=false -Doptimization=2 -Db_sanitize=none -Db_coverage=false -Ddebug_checks=auto
	fi
	if [ "${GYR_C_DECODER:-0}" = 1 ]; then
		set -- "$@" -Ddecoder=c
	else
		set -- "$@" -Ddecoder=gyr
	fi
	set -- "$@" "-Dc_args=${CFLAGS:-}"
	_mb_cc=${CC:-cc}
	mkdir -p "$_mb_dir" || return 1
	_mb_log=$_mb_dir/meson-build.log
	if [ ! -f "$_mb_dir/build.ninja" ]; then
		CC=$_mb_cc meson setup "$@" "$_mb_dir" >"$_mb_log" 2>&1
	elif [ "$(cat "$_mb_dir/.gyr-cc" 2>/dev/null)" != "$_mb_cc" ]; then
		CC=$_mb_cc meson setup --wipe "$@" "$_mb_dir" >"$_mb_log" 2>&1
	else
		meson configure "$@" "$_mb_dir" >"$_mb_log" 2>&1
	fi || { cat "$_mb_log" >&2; return 1; }
	printf '%s\n' "$_mb_cc" >"$_mb_dir/.gyr-cc"
	meson compile -C "$_mb_dir" ${JOBS:+-j "$JOBS"} >>"$_mb_log" 2>&1 ||
		{ cat "$_mb_log" >&2; return 1; }
}
