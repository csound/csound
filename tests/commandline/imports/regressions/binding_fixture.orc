giProbeValue = 8

opcode ProbePrint(value:i):void
  prints "QUALIFIED_VALUE=%d\n", value
endop

opcode ProbeNoInput():void
  prints "QUALIFIED_NO_INPUT\n"
endop

instr PlainVoice
  prints "PLAIN_INSTRUMENT\n"
endin

instr +PriorityVoice
  prints "PRIORITY_INSTRUMENT\n"
endin
