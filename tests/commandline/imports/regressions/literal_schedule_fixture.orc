giLocalHits init 0
; A reference variable does not declare an instrument with that name.
gExternal:InstrDef = Voice

instr Voice
  giLocalHits += p4
  if p4 == 4 then
    assert frac(p1) == .25
  endif
endin

opcode StartVoice():void
  eventi "i", "Voice", .012, .002, 8
endop

instr Caller
  schedule Voice, 0, .002, 1
  schedule "Voice", .004, .002, 2
  schedule "Voice.25", .008, .002, 4
  StartVoice()
  schedule "gExternal", .016, .002, 2
endin
