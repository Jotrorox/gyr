-- Lua 5.5.1 files.lua lines 197-208, 603-622 and 625-634.
-- tests/run.sh supplies the files in place of io.open.
local file = "yield.lua"
f = coroutine.wrap(dofile)
assert(f(file) == 10)
assert(f(100, 101) == 20)
assert(f(200) == 100 + 200 * 101)
file = "env.lua"
-- 'loadfile' with 'env'
do
  local t = {b = 12, c = "xuxu", d = print}
  local f = assert(loadfile(file, 't', t))
  local b, c, d = f(1)
  assert(t.a == 15 and b == 12 and c == t.c and d == print)
  assert(f() == t)
  f = assert(loadfile(file, 't', nil))
  assert(f() == nil)
  f = assert(loadfile(file))
  assert(f() == _G)
end
-- 'loadfile' x modes
do
  file = "text.lua"
  local s, m = loadfile(file, 'b')
  assert(not s and string.find(m, "a text chunk"))
  file = "binary.lua"
  local s, m = loadfile(file, 't')
  assert(not s and string.find(m, "a binary chunk"))
end
