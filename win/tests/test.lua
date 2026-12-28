-- Lua 5.4 on Proxima, through the Windows layer
print(_VERSION .. " on " .. (os.getenv("OS") or "?"))
local t = {}
for i = 1, 100000 do t[i] = i * i end
local s = 0
for _, v in ipairs(t) do s = s + v end
print("sum of squares", s)
print(string.format("pi %.10f, sqrt2 %.6f, 2^0.5 %g, %5.1f%%", math.pi, math.sqrt(2), 2 ^ 0.5, 12.34))
local words = {}
for w in ("the quick brown fox jumps over the lazy dog"):gmatch("%a+") do words[#words + 1] = w:upper() end
table.sort(words)
print(table.concat(words, ","))
local co = coroutine.wrap(function(a) for i = 1, 3 do a = coroutine.yield(a * 2) end return "done" end)
print("coroutine", co(1), co(5), co(7), co(9))
local ok, err = pcall(function() error({ code = 42 }) end)
print("pcall", ok, type(err) == "table" and err.code)
local f = assert(io.open("lua_out.txt", "w"))
for i = 1, 5 do f:write("row ", i, "\n") end
f:close()
local n = 0
for line in io.lines("lua_out.txt") do n = n + 1 end
print("file lines", n)
print("time", os.time() > 1700000000, os.date("!%Y-%m-%d", 0))
local fib
fib = function(k) if k < 2 then return k end return fib(k - 1) + fib(k - 2) end
local c0 = os.clock()
print("fib(27)", fib(27), string.format("%.0f ms", (os.clock() - c0) * 1000))
print(("%d %s %q"):format(7, tostring(nil), "a\nb"))
print("utf8", utf8.char(0xD55C, 0xAE00), #utf8.char(0xD55C))
os.exit(3)
