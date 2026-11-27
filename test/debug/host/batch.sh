#!/bin/sh
# The debugger test/debug/host.sh names to mote debug (docs/debug.md
# §14.8): mote runs it as `gdb -q -x NAME.gdb` or `lldb -s NAME.lldb`; this
# runs the real one ($MOTE_DEBUG_REAL, a command: gdb, lldb, or gdb in a
# container) on the same init script and then on $MOTE_DEBUG_CMDS, in batch
# mode, so the session ends by itself.
set -u
real=${MOTE_DEBUG_REAL:?}
cmds=${MOTE_DEBUG_CMDS:?}
if [ "$1" = -s ]; then   # lldb -s INIT
	exec $real -b -s "$2" -s "$cmds"
fi
# gdb -q -x INIT
exec $real -q -batch -x "$3" -x "$cmds"
