# Sign a copy of the csound command with the hardened runtime and use the JIT.
# If ALLOWED is OFF the entitlement is taken out, so it has to interpret: macOS
# ends a process that tries to make code without being allowed to. If ALLOWLIST is
# ON it also gets jit-write-allowlist, which rules out the way that we write code,
# with the hardened runtime (HARDENED) or without.

file(REMOVE_RECURSE "${OUTPUT}")
file(MAKE_DIRECTORY "${OUTPUT}")
file(READ "${ENTITLEMENTS}" entitlements)
if(NOT ALLOWED)
    string(REGEX REPLACE "<key>com.apple.security.cs.allow-jit</key>[ \t\n]*<true/>"
        "" entitlements "${entitlements}")
endif()
if(ALLOWLIST)
    string(REPLACE "</dict>"
        "<key>com.apple.security.cs.jit-write-allowlist</key><true/></dict>"
        entitlements "${entitlements}")
endif()
if(ALLOWED AND NOT ALLOWLIST)
    set(compiles ON)
    set(expected "JIT filt compiled for")
else()
    set(compiles OFF)
    set(expected "JIT filt interpreted: executable memory is not available")
endif()
set(runtime --options runtime)
if(DEFINED HARDENED AND NOT HARDENED)
    set(runtime "")
endif()
file(WRITE "${OUTPUT}/entitlements" "${entitlements}")
file(WRITE "${OUTPUT}/test.csd" "<CsoundSynthesizer>
<CsInstruments>
ksmps = 64
nchnls = 1
0dbfs = 1
opcode filt,a,ak
  setksmps 1
  ain, kc xin
  ky init 0
  ky = ky + kc * (ain[0] - ky)
  xout a(ky)
endop
instr 1
  a1 oscili 0.3, 440
  a2 filt a1, 0.2
  out a2
endin
</CsInstruments>
<CsScore>
i1 0 0.1
</CsScore>
</CsoundSynthesizer>
")
configure_file("${CSOUND}" "${OUTPUT}/csound" COPYONLY)
execute_process(
    COMMAND codesign --force --sign - ${runtime}
        --entitlements "${OUTPUT}/entitlements" "${OUTPUT}/csound"
    RESULT_VARIABLE result ERROR_VARIABLE log)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "codesign failed: ${log}")
endif()
execute_process(
    COMMAND "${OUTPUT}/csound" --enable-jit -v512 -n "${OUTPUT}/test.csd"
    RESULT_VARIABLE result OUTPUT_VARIABLE log ERROR_VARIABLE log)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "csound ended with ${result}: ${log}")
endif()
string(FIND "${log}" "${expected}" found)
if(found EQUAL -1)
    message(FATAL_ERROR "No '${expected}' in: ${log}")
endif()
# It says "compiled" before it asks for executable memory.
if(compiles AND log MATCHES "JIT filt interpreted")
    message(FATAL_ERROR "Interpreted, but it should be compiled: ${log}")
endif()
