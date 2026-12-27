<CsTest>
description = "run of an Opcode array does not run an object whose i-rate array element a UDO before it in the array has just removed"

[expect]
exit = 1
stderr = ["(opcode run) line 39: opcode object array argument resized since init"]
output = ["103.00000", "303.00000", "104.00000"]
output_excludes = ["304.00000", "105.00000", "Segmentation fault", "AddressSanitizer"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 1000
ksmps = 10

times@global:i[] init 3
gkblock init 0
gkone init 1

opcode shrink(time:i, value:k):void
  if gkblock == 4 then
    trim times, gkone
  endif
endop

; Both printk objects have run often enough to skip most checks when the UDO
; between them leaves the array with one element.
instr 1
  objects:Opcode[] init 3
  objects[0] = create(opcoderef("printk"))
  objects[1] = create(opcoderef("shrink"))
  objects[2] = create(opcoderef("printk"))
  values:k[] init 3
  gkblock += 1
  values[0] = 100 + gkblock
  values[2] = 300 + gkblock
  run objects, times, values
endin

</CsInstruments>
<CsScore>
i 1 0 0.06
</CsScore>
</CsoundSynthesizer>
