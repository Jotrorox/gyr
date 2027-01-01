#!/bin/sh
# meson install's copy of std/ and lib/ (meson.build): the files of each
# source directory under DATADIR (share/gyr), as share/gyr/std and
# share/gyr/lib, which gyr finds beside an installed binary (default_std in
# src/driver.c, and lib = "NAME" in [deps]).
#
# In a git checkout the files copied are those git tracks or would track,
# so nothing it ignores goes along: no .gyr/ caches, no built examples.
# Outside one (a release tarball), every file but .gyr/, *.dSYM/ and
# .DS_Store. A directory installed before is replaced as a whole, so a
# module removed from the tree does not linger in the installed copy.
#
# usage (meson sets MESON_SOURCE_ROOT, MESON_INSTALL_DESTDIR_PREFIX and,
# for meson install --dry-run, MESON_INSTALL_DRY_RUN):
#
#   sh tools/install_tree.sh DATADIR DIR...

set -eu

src=${MESON_SOURCE_ROOT:?install_tree.sh runs from meson install}
[ $# -ge 2 ] || { echo "usage: install_tree.sh DATADIR DIR..." >&2; exit 2; }
case $1 in
/*) dest=${DESTDIR:-}$1 ;;
*) dest=${MESON_INSTALL_DESTDIR_PREFIX:?}/$1 ;;
esac
shift
dry=${MESON_INSTALL_DRY_RUN:-}

# list DIR: the files of DIR to install, relative to the source root
list() {
	if git -C "$src" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
		git -C "$src" -c core.quotepath=off ls-files --cached --others --exclude-standard -- "$1/"
	else
		(cd "$src" && find "$1" \( -name .gyr -o -name '*.dSYM' \) -prune -o \
			\( -type f -o -type l \) ! -name .DS_Store -print)
	fi
}

tmp=
trap '[ -n "$tmp" ] && rm -rf "$tmp"' EXIT
for d in "$@"; do
	[ -d "$src/$d" ] || { echo "install_tree.sh: no directory $src/$d" >&2; exit 1; }
	if [ -n "$dry" ]; then
		echo "Would install $(list "$d" | wc -l | tr -d ' ') files of $d/ to $dest/$d"
		continue
	fi
	mkdir -p "$dest"
	tmp=$dest/.$d.new.$$
	rm -rf "$tmp"
	last=
	list "$d" | while IFS= read -r f; do
		[ -f "$src/$f" ] || continue   # tracked, but deleted in the work tree
		rel=${f#"$d"/}
		dir=$(dirname "$rel")
		if [ "$dir" != "$last" ]; then
			mkdir -p "$tmp/$dir"
			last=$dir
		fi
		cp "$src/$f" "$tmp/$rel"
	done
	[ -d "$tmp" ] || mkdir -p "$tmp"
	n=$(find "$tmp" -type f | wc -l | tr -d ' ')
	rm -rf "${dest:?}/$d"
	mv "$tmp" "$dest/$d"
	tmp=
	echo "Installing $n files of $d/ to $dest/$d"
done
