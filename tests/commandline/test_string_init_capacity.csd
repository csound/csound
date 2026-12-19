<CsTest>
description = "init(str, capacity) initializes a string and reserves capacity without changing its value"
[expect]
exit = 0
output = ["string init capacity passed"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10
instr 1
  Sempty = init("", 100)
  if strcmp(Sempty, "") != 0 then
    prints "init with capacity changed an empty string\n"
    exitnow 1
  endif
  Sseeded = init("seed", 100)
  if strcmp(Sseeded, "seed") != 0 then
    prints "init with capacity changed the initial string\n"
    exitnow 1
  endif
  Slong = "12345678901234567890123456789012345678901234567890123456789012345678901234567890"
  Scopied = init(Slong, 4)
  if strcmp(Scopied, Slong) != 0 then
    prints "init with a small capacity truncated a longer string\n"
    exitnow 1
  endif
  Szero = init("value", 0)
  if strcmp(Szero, "value") != 0 then
    prints "init with zero capacity changed the initial string\n"
    exitnow 1
  endif
  Slegacy init "", 100
  if strcmp(Slegacy, "") != 0 then
    prints "init statement form with capacity changed an empty string\n"
    exitnow 1
  endif
  Sself = init("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", 4)
  Sself = init(Sself, 100)
  if strcmp(Sself, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != 0 then
    prints "init of a string from itself changed its text\n"
    exitnow 1
  endif
  Sself = init(Sself, 4)
  if strcmp(Sself, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != 0 then
    prints "init of a string from itself changed its text when shrinking the request\n"
    exitnow 1
  endif
  prints "string init capacity passed\n"
endin
</CsInstruments>
<CsScore>
i 1 0 0.01
e
</CsScore>
</CsoundSynthesizer>
