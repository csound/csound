LOCAL_PATH := $(call my-dir)
include $(CLEAR_VARS)

CSOUND_SRC_ROOT := ../../../..
LIBSNDFILE_SRC_DIR := $(NDK_MODULE_PATH)/libsndfile-android/jni/

# Regenerate the parser for direct ndk-build calls too. The NDK reads this
# makefile once per ABI, so define the shared generation rules only once.
ifndef CSOUND_ANDROID_PARSER_RULES
CSOUND_ANDROID_PARSER_RULES := 1
CSOUND_BISON ?= bison
$(LOCAL_PATH)/csound_orcparse.c: $(LOCAL_PATH)/$(CSOUND_SRC_ROOT)/Engine/csound_orc.y $(LOCAL_PATH)/Android.mk
	$(CSOUND_BISON) -d -pcsound_orc --report=itemset -o $@ $<

# Bison writes both files. Rebuild the pair if only the header was removed.
ifeq ($(wildcard $(LOCAL_PATH)/csound_orcparse.h),)
.PHONY: csound-android-parser-header-missing
$(LOCAL_PATH)/csound_orcparse.c: csound-android-parser-header-missing
endif

$(LOCAL_PATH)/csound_orcparse.h: $(LOCAL_PATH)/csound_orcparse.c
	@test -f $@
endif

LOCAL_MODULE   := csoundandroid
LOCAL_C_INCLUDES := $(LOCAL_PATH)/$(CSOUND_SRC_ROOT)/third_party/pffft/include/pffft
LOCAL_C_INCLUDES += $(LIBSNDFILE_SRC_DIR) $(HOME)/include $(LOCAL_PATH)/../../../../H $(LOCAL_PATH)/../../../../include $(LOCAL_PATH)/../../../../ $(LIBSNDFILE_SRC_DIR) $(LOCAL_PATH)/../../../../Engine $(LOCAL_PATH)/../../../../interfaces

ifeq ($(NDK_TOOLCHAIN_VERSION),clang)
LOCAL_CFLAGS := -std=c11 -O3 -DUSE_LIBSNDFILE -DENABLE_OPCODEDIR_WARNINGS -D__BUILDING_LIBCSOUND -DENABLE_NEW_PARSER -DLINUX -DHAVE_DIRENT_H -DHAVE_FCNTL_H -DHAVE_UNISTD_H -DHAVE_STDINT_H -DHAVE_SYS_TIME_H -DHAVE_SYS_TYPES_H -DHAVE_TERMIOS_H -DHAVE_STRTOK_R -DHAVE_PTHREAD -DHAVE_ATOMIC_BUILTIN -mllvm -unroll-allow-partial -mllvm -unroll-runtime -funsafe-math-optimizations -ffast-math -fno-finite-math-only -DPARCS -DGIT_HASH_VALUE=`git rev-parse HEAD`
else
LOCAL_CFLAGS := -std=c11 -O3 -DUSE_LIBSNDFILE -DENABLE_OPCODEDIR_WARNINGS -D__BUILDING_LIBCSOUND -DENABLE_NEW_PARSER -DLINUX -DHAVE_DIRENT_H -DHAVE_FCNTL_H -DHAVE_UNISTD_H -DHAVE_STDINT_H -DHAVE_SYS_TIME_H -DHAVE_SYS_TYPES_H -DHAVE_TERMIOS_H -DHAVE_STRTOK_R -DHAVE_PTHREAD -DHAVE_ATOMIC_BUILTIN -unroll-allow-partial -unroll-runtime -funsafe-math-optimizations -ffast-math -fno-finite-math-only -DPFFFT_SIMD_DISABLE -DPARCS -DGIT_HASH_VALUE=`git rev-parse HEAD`
endif

LOCAL_CPPFLAGS += -std=c++11 -pthread -frtti -fexceptions
LOCAL_LDFLAGS += -Wl,--export-dynamic -L$(LIBSNDFILE_SRC_DIR)

ifeq ($(TARGET_ARCH_ABI),$(filter $(TARGET_ARCH_ABI), armeabi-v7a | arm64-v8a ))
LOCAL_ARM_NEON  := true
LOCAL_CFLAGS += -DHAVE_NEON #-mfpu=neon -mfloat-abi=softfp
endif # TARGET_ARCH_ABI == armeabi-v7a |arm64-v8a

ifeq ($(TARGET_ARCH_ABI),$(filter $(TARGET_ARCH_ABI), x86 | x86_64))
LOCAL_CFLAGS += -DPFFFT_SIMD_DISABLE
endif # TARGET_ARCH_ABI ==
###

LOCAL_SRC_FILES := $(CSOUND_SRC_ROOT)/Engine/auxfd.c \
$(CSOUND_SRC_ROOT)/Engine/cfgvar.c \
$(CSOUND_SRC_ROOT)/Engine/corfiles.c \
$(CSOUND_SRC_ROOT)/Engine/entry.c \
$(CSOUND_SRC_ROOT)/Engine/environ.c \
$(CSOUND_SRC_ROOT)/Engine/extract.c \
$(CSOUND_SRC_ROOT)/Engine/fgens.c \
$(CSOUND_SRC_ROOT)/Engine/filesys.c \
$(CSOUND_SRC_ROOT)/Engine/insert.c \
$(CSOUND_SRC_ROOT)/Engine/srconvert.c \
$(CSOUND_SRC_ROOT)/Engine/udo.c \
$(CSOUND_SRC_ROOT)/Engine/linevent.c \
$(CSOUND_SRC_ROOT)/Engine/memalloc.c \
$(CSOUND_SRC_ROOT)/Engine/memfiles.c \
$(CSOUND_SRC_ROOT)/Engine/musmon.c \
$(CSOUND_SRC_ROOT)/Engine/namedins.c \
$(CSOUND_SRC_ROOT)/Engine/opcode_deprecation.c \
$(CSOUND_SRC_ROOT)/Engine/rdscor.c \
$(CSOUND_SRC_ROOT)/Engine/scsort.c \
$(CSOUND_SRC_ROOT)/Engine/scxtract.c \
$(CSOUND_SRC_ROOT)/Engine/sort.c \
$(CSOUND_SRC_ROOT)/Engine/sread.c \
$(CSOUND_SRC_ROOT)/Engine/swritestr.c \
$(CSOUND_SRC_ROOT)/Engine/twarp.c \
$(CSOUND_SRC_ROOT)/Engine/csound_type_system.c \
$(CSOUND_SRC_ROOT)/Engine/csound_standard_types.c \
$(CSOUND_SRC_ROOT)/Engine/csound_data_structures.c \
$(CSOUND_SRC_ROOT)/Engine/csound_module.c \
$(CSOUND_SRC_ROOT)/Engine/ugen.c \
$(CSOUND_SRC_ROOT)/InOut/soundfile.c \
$(CSOUND_SRC_ROOT)/InOut/libsnd.c \
$(CSOUND_SRC_ROOT)/InOut/libsnd_u.c \
$(CSOUND_SRC_ROOT)/InOut/midifile.c \
$(CSOUND_SRC_ROOT)/InOut/midirecv.c \
$(CSOUND_SRC_ROOT)/InOut/midisend.c \
$(CSOUND_SRC_ROOT)/InOut/winascii.c \
$(CSOUND_SRC_ROOT)/InOut/windin.c \
$(CSOUND_SRC_ROOT)/InOut/window.c \
$(CSOUND_SRC_ROOT)/InOut/winEPS.c \
$(CSOUND_SRC_ROOT)/InOut/circularbuffer.c \
$(CSOUND_SRC_ROOT)/OOps/aops.c \
$(CSOUND_SRC_ROOT)/OOps/audio_mul_add.c \
$(CSOUND_SRC_ROOT)/OOps/array_ops.c \
$(CSOUND_SRC_ROOT)/OOps/assert_ops.c \
$(CSOUND_SRC_ROOT)/OOps/bus.c \
$(CSOUND_SRC_ROOT)/OOps/cmath.c \
$(CSOUND_SRC_ROOT)/OOps/complex_ops.c \
$(CSOUND_SRC_ROOT)/OOps/diskin2.c \
$(CSOUND_SRC_ROOT)/OOps/disprep.c \
$(CSOUND_SRC_ROOT)/OOps/dumpf.c \
$(CSOUND_SRC_ROOT)/OOps/fftlib.c \
$(CSOUND_SRC_ROOT)/OOps/lpred.c \
$(CSOUND_SRC_ROOT)/OOps/pffft.c \
$(CSOUND_SRC_ROOT)/OOps/pffft_double.c \
$(CSOUND_SRC_ROOT)/OOps/inst_ops.c \
$(CSOUND_SRC_ROOT)/OOps/goto_ops.c \
$(CSOUND_SRC_ROOT)/OOps/midiinterop.c \
$(CSOUND_SRC_ROOT)/OOps/midiops.c \
$(CSOUND_SRC_ROOT)/OOps/midiout.c \
$(CSOUND_SRC_ROOT)/OOps/mxfft.c \
$(CSOUND_SRC_ROOT)/OOps/oscils.c \
$(CSOUND_SRC_ROOT)/OOps/pstream.c \
$(CSOUND_SRC_ROOT)/OOps/pvfileio.c \
$(CSOUND_SRC_ROOT)/OOps/pvsanal.c \
$(CSOUND_SRC_ROOT)/OOps/random.c \
$(CSOUND_SRC_ROOT)/OOps/readline.c \
$(CSOUND_SRC_ROOT)/OOps/remote.c \
$(CSOUND_SRC_ROOT)/OOps/schedule.c \
$(CSOUND_SRC_ROOT)/OOps/sndinfUG.c \
$(CSOUND_SRC_ROOT)/OOps/str_ops.c \
$(CSOUND_SRC_ROOT)/OOps/structs.c \
$(CSOUND_SRC_ROOT)/OOps/ugens1.c \
$(CSOUND_SRC_ROOT)/OOps/ugens2.c \
$(CSOUND_SRC_ROOT)/OOps/wavelet_coeffs.c \
$(CSOUND_SRC_ROOT)/OOps/wavelets.c \
$(CSOUND_SRC_ROOT)/OOps/ugens3.c \
$(CSOUND_SRC_ROOT)/OOps/ugens4.c \
$(CSOUND_SRC_ROOT)/OOps/ugens5.c \
$(CSOUND_SRC_ROOT)/OOps/ugens6.c \
$(CSOUND_SRC_ROOT)/OOps/ugtabs.c \
$(CSOUND_SRC_ROOT)/OOps/ugrw1.c \
$(CSOUND_SRC_ROOT)/OOps/vdelay.c \
$(CSOUND_SRC_ROOT)/OOps/compile_ops.c \
$(CSOUND_SRC_ROOT)/Opcodes/babo.c \
$(CSOUND_SRC_ROOT)/Opcodes/bilbar.c \
$(CSOUND_SRC_ROOT)/Opcodes/compress.c \
$(CSOUND_SRC_ROOT)/Opcodes/eqfil.c \
$(CSOUND_SRC_ROOT)/Opcodes/Vosim.c \
$(CSOUND_SRC_ROOT)/Opcodes/pinker.c \
$(CSOUND_SRC_ROOT)/Opcodes/pitch.c  \
$(CSOUND_SRC_ROOT)/OOps/midiops3.c   \
$(CSOUND_SRC_ROOT)/OOps/pitch0.c   \
$(CSOUND_SRC_ROOT)/Opcodes/spectra.c  \
$(CSOUND_SRC_ROOT)/Opcodes/ambicode1.c \
$(CSOUND_SRC_ROOT)/Opcodes/sfont.c  \
$(CSOUND_SRC_ROOT)/Opcodes/grain4.c  \
$(CSOUND_SRC_ROOT)/Opcodes/hrtferX.c  \
$(CSOUND_SRC_ROOT)/Opcodes/loscilx.c \
$(CSOUND_SRC_ROOT)/Opcodes/minmax.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pan2.c  \
$(CSOUND_SRC_ROOT)/Opcodes/phisem.c \
$(CSOUND_SRC_ROOT)/Opcodes/arrays.c \
$(CSOUND_SRC_ROOT)/Opcodes/hrtfopcodes.c  \
$(CSOUND_SRC_ROOT)/Opcodes/vbap.c  \
$(CSOUND_SRC_ROOT)/Opcodes/vaops.c  \
$(CSOUND_SRC_ROOT)/Opcodes/ugakbari.c  \
$(CSOUND_SRC_ROOT)/Opcodes/harmon.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pitchtrack.c  \
$(CSOUND_SRC_ROOT)/Opcodes/partikkel.c  \
$(CSOUND_SRC_ROOT)/Opcodes/shape.c  \
$(CSOUND_SRC_ROOT)/Opcodes/tabaudio.c  \
$(CSOUND_SRC_ROOT)/Opcodes/tabsum.c \
$(CSOUND_SRC_ROOT)/Opcodes/crossfm.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pvlock.c  \
$(CSOUND_SRC_ROOT)/Opcodes/fareyseq.c  \
$(CSOUND_SRC_ROOT)/Opcodes/modmatrix.c  \
$(CSOUND_SRC_ROOT)/Opcodes/scoreline.c  \
$(CSOUND_SRC_ROOT)/Opcodes/modal4.c \
$(CSOUND_SRC_ROOT)/Opcodes/physutil.c  \
$(CSOUND_SRC_ROOT)/Opcodes/physmod.c  \
$(CSOUND_SRC_ROOT)/Opcodes/mandolin.c  \
$(CSOUND_SRC_ROOT)/Opcodes/singwave.c \
$(CSOUND_SRC_ROOT)/Opcodes/fm4op.c  \
$(CSOUND_SRC_ROOT)/Opcodes/moog1.c  \
$(CSOUND_SRC_ROOT)/Opcodes/shaker.c  \
$(CSOUND_SRC_ROOT)/Opcodes/bowedbar.c \
$(CSOUND_SRC_ROOT)/Opcodes/gab/tabmorph.c \
$(CSOUND_SRC_ROOT)/Opcodes/gab/hvs.c \
$(CSOUND_SRC_ROOT)/Opcodes/gab/newgabopc.c \
$(CSOUND_SRC_ROOT)/Opcodes/ftest.c \
$(CSOUND_SRC_ROOT)/Opcodes/hrtfearly.c \
$(CSOUND_SRC_ROOT)/Opcodes/hrtfreverb.c \
$(CSOUND_SRC_ROOT)/Opcodes/cpumeter.c \
$(CSOUND_SRC_ROOT)/Opcodes/gendy.c \
$(CSOUND_SRC_ROOT)/Opcodes/sc_noise.c \
$(CSOUND_SRC_ROOT)/Opcodes/squinewave.c \
$(CSOUND_SRC_ROOT)/Opcodes/sequencer.c \
$(CSOUND_SRC_ROOT)/Top/argdecode.c \
$(CSOUND_SRC_ROOT)/Top/csound_debug.c \
$(CSOUND_SRC_ROOT)/Top/csmodule.c \
$(CSOUND_SRC_ROOT)/Top/csound_perf.c \
$(CSOUND_SRC_ROOT)/Top/csound_events.c \
$(CSOUND_SRC_ROOT)/Top/csound_rtio.c \
$(CSOUND_SRC_ROOT)/Top/csound_messages.c \
$(CSOUND_SRC_ROOT)/Top/csound_time.c \
$(CSOUND_SRC_ROOT)/Top/csound.c \
$(CSOUND_SRC_ROOT)/Top/getstring.c \
$(CSOUND_SRC_ROOT)/Top/main.c \
$(CSOUND_SRC_ROOT)/Top/new_opts.c \
$(CSOUND_SRC_ROOT)/Top/one_file.c \
$(CSOUND_SRC_ROOT)/Top/opcode.c \
$(CSOUND_SRC_ROOT)/Top/threads.c \
$(CSOUND_SRC_ROOT)/Top/utility.c \
$(CSOUND_SRC_ROOT)/Top/server.c \
$(CSOUND_SRC_ROOT)/Top/threadsafe.c \
$(CSOUND_SRC_ROOT)/Opcodes/ambicode.c       \
$(CSOUND_SRC_ROOT)/Opcodes/afilters.c       \
$(CSOUND_SRC_ROOT)/Opcodes/bbcut.c          \
$(CSOUND_SRC_ROOT)/Opcodes/biquad.c \
$(CSOUND_SRC_ROOT)/Opcodes/butter.c         \
$(CSOUND_SRC_ROOT)/Opcodes/clfilt.c         \
$(CSOUND_SRC_ROOT)/Opcodes/cross2.c \
$(CSOUND_SRC_ROOT)/Opcodes/dam.c            \
$(CSOUND_SRC_ROOT)/Opcodes/dcblockr.c       \
$(CSOUND_SRC_ROOT)/Opcodes/filter.c \
$(CSOUND_SRC_ROOT)/Opcodes/flanger.c        \
$(CSOUND_SRC_ROOT)/Opcodes/follow.c         \
$(CSOUND_SRC_ROOT)/Opcodes/fout.c \
$(CSOUND_SRC_ROOT)/Opcodes/freeverb.c       \
$(CSOUND_SRC_ROOT)/Opcodes/ftconv.c         \
$(CSOUND_SRC_ROOT)/Opcodes/ftgen.c \
$(CSOUND_SRC_ROOT)/Opcodes/gab/gab.c        \
$(CSOUND_SRC_ROOT)/Opcodes/gab/vectorial.c  \
$(CSOUND_SRC_ROOT)/Opcodes/grain.c \
$(CSOUND_SRC_ROOT)/Opcodes/locsig.c         \
$(CSOUND_SRC_ROOT)/Opcodes/lowpassr.c       \
$(CSOUND_SRC_ROOT)/Opcodes/metro.c \
$(CSOUND_SRC_ROOT)/Oops/midiops2.c       \
$(CSOUND_SRC_ROOT)/Opcodes/midiops3.c       \
$(CSOUND_SRC_ROOT)/Opcodes/newfils.c \
$(CSOUND_SRC_ROOT)/Opcodes/nlfilt.c         \
$(CSOUND_SRC_ROOT)/Opcodes/oscbnk.c         \
$(CSOUND_SRC_ROOT)/Opcodes/pluck.c \
$(CSOUND_SRC_ROOT)/Opcodes/repluck.c        \
$(CSOUND_SRC_ROOT)/Opcodes/reverbsc.c       \
$(CSOUND_SRC_ROOT)/Opcodes/seqtime.c \
$(CSOUND_SRC_ROOT)/Opcodes/sndloop.c        \
$(CSOUND_SRC_ROOT)/Opcodes/sndwarp.c        \
$(CSOUND_SRC_ROOT)/Opcodes/space.c \
$(CSOUND_SRC_ROOT)/Opcodes/spat3d.c         \
$(CSOUND_SRC_ROOT)/Opcodes/syncgrain.c      \
$(CSOUND_SRC_ROOT)/Opcodes/ugens7.c \
$(CSOUND_SRC_ROOT)/Opcodes/ugens9.c         \
$(CSOUND_SRC_ROOT)/Opcodes/ugensa.c         \
$(CSOUND_SRC_ROOT)/Opcodes/uggab.c \
$(CSOUND_SRC_ROOT)/Opcodes/ugmoss.c         \
$(CSOUND_SRC_ROOT)/Opcodes/ugnorman.c       \
$(CSOUND_SRC_ROOT)/Opcodes/ugsc.c \
$(CSOUND_SRC_ROOT)/Opcodes/wave-terrain.c   \
$(CSOUND_SRC_ROOT)/Opcodes/stdopcod.c \
$(CSOUND_SRC_ROOT)/Opcodes/socksend.c \
$(CSOUND_SRC_ROOT)/Opcodes/sockrecv.c \
$(CSOUND_SRC_ROOT)/Opcodes/ifd.c  \
$(CSOUND_SRC_ROOT)/Opcodes/partials.c  \
$(CSOUND_SRC_ROOT)/Opcodes/psynth.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pvsbasic.c \
$(CSOUND_SRC_ROOT)/Opcodes/pvscent.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pvsdemix.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pvs_ops.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pvsband.c \
$(CSOUND_SRC_ROOT)/Opcodes/pvsbuffer.c \
$(CSOUND_SRC_ROOT)/Opcodes/pvsgendy.c \
$(CSOUND_SRC_ROOT)/Opcodes/dsputil.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pvadd.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pvinterp.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pvocext.c \
$(CSOUND_SRC_ROOT)/Opcodes/pvread.c  \
$(CSOUND_SRC_ROOT)/Opcodes/ugens8.c  \
$(CSOUND_SRC_ROOT)/Opcodes/vpvoc.c  \
$(CSOUND_SRC_ROOT)/Opcodes/pvoc.c \
$(CSOUND_SRC_ROOT)/Opcodes/wpfilters.c \
$(CSOUND_SRC_ROOT)/Opcodes/zak.c \
$(CSOUND_SRC_ROOT)/Opcodes/lufs.c \
$(CSOUND_SRC_ROOT)/Opcodes/wterrain2.c \
$(CSOUND_SRC_ROOT)/Opcodes/sterrain.c \
$(CSOUND_SRC_ROOT)/Opcodes/date.c \
$(CSOUND_SRC_ROOT)/Opcodes/liveconv.c \
$(CSOUND_SRC_ROOT)/Opcodes/system_call.c \
$(CSOUND_SRC_ROOT)/Opcodes/gammatone.c \
$(CSOUND_SRC_ROOT)/Opcodes/fareygen.c \
$(CSOUND_SRC_ROOT)/Opcodes/quadbezier.c \
$(CSOUND_SRC_ROOT)/Opcodes/framebuffer.c \
$(CSOUND_SRC_ROOT)/Opcodes/cellular.c \
$(CSOUND_SRC_ROOT)/Opcodes/exciter.c \
$(CSOUND_SRC_ROOT)/Opcodes/buchla.c \
$(CSOUND_SRC_ROOT)/Opcodes/select.c \
$(CSOUND_SRC_ROOT)/Opcodes/serial.c \
$(CSOUND_SRC_ROOT)/Opcodes/control.c \
$(CSOUND_SRC_ROOT)/Opcodes/counter.c \
$(CSOUND_SRC_ROOT)/Opcodes/scansyn.c \
$(CSOUND_SRC_ROOT)/Opcodes/scansynx.c \
$(CSOUND_SRC_ROOT)/Opcodes/platerev.c \
$(CSOUND_SRC_ROOT)/Opcodes/urandom.c \
$(CSOUND_SRC_ROOT)/Opcodes/ampmidid.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/arrayops.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/doppler.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/ftsamplebank.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/lfsr.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/mixer.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/padsynth_gen.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/signalflowgraph.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/trigEnvSegs.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/pvsops.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/bformdec2.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/dbap.c \
$(CSOUND_SRC_ROOT)/Opcodes/tl/fractalnoise.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/emugens/emugens.c \
$(CSOUND_SRC_ROOT)/Opcodes/emugens/scugens.c \
$(CSOUND_SRC_ROOT)/Opcodes/stm.c \
$(CSOUND_SRC_ROOT)/Opcodes/strlosc.c \
$(CSOUND_SRC_ROOT)/Engine/csound_orc_semantics.c \
$(CSOUND_SRC_ROOT)/Engine/csound_orc_structs.c \
$(CSOUND_SRC_ROOT)/Engine/csound_pre_shared.c \
$(CSOUND_SRC_ROOT)/Engine/csound_orc_expressions.c \
$(CSOUND_SRC_ROOT)/Engine/csound_orc_optimize.c \
$(CSOUND_SRC_ROOT)/Engine/csound_orc_compile.c \
$(CSOUND_SRC_ROOT)/Engine/new_orc_parser.c \
$(CSOUND_SRC_ROOT)/Engine/symbtab.c \
$(CSOUND_SRC_ROOT)/Opcodes/mp3in.c \
$(CSOUND_SRC_ROOT)/InOut/libmpadec/layer1.c \
$(CSOUND_SRC_ROOT)/InOut/libmpadec/layer2.c \
$(CSOUND_SRC_ROOT)/InOut/libmpadec/layer3.c \
$(CSOUND_SRC_ROOT)/InOut/libmpadec/synth.c \
$(CSOUND_SRC_ROOT)/InOut/libmpadec/tables.c \
$(CSOUND_SRC_ROOT)/InOut/libmpadec/mpadec.c \
$(CSOUND_SRC_ROOT)/InOut/libmpadec/mp3dec.c \
csound_orclex.c \
csound_prelex.c \
csound_prslex.c \
csound_orcparse.c \
rtopensl.c \
rtaudio.c \
AndroidCsound.cpp \
AndroidMidi.c \
$(CSOUND_SRC_ROOT)/Top/csPerfThread.cpp \
java_interfaceJAVA_wrap.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/paulstretch.c \
$(CSOUND_SRC_ROOT)/Engine/cs_new_dispatch.c \
$(CSOUND_SRC_ROOT)/Engine/cs_par_base.c \
cs_glue.cpp \
$(CSOUND_SRC_ROOT)/Opcodes/savgol.c \
$(CSOUND_SRC_ROOT)/Opcodes/remap.c
#CsoundObj.cpp

# Some sources include the generated header through csound_orc.h. Generate it
# before compiling any of them, including on a clean parallel build.
$(addprefix $(LOCAL_PATH)/,$(filter-out csound_orcparse.c,$(LOCAL_SRC_FILES))): | $(LOCAL_PATH)/csound_orcparse.h

LOCAL_LDLIBS += -llog -lOpenSLES -laaudio -lamidi -ldl -lm -lc


# For building with all plugins use:

#LOCAL_SHARED_LIBRARIES += LuaCsound fluidOpcodes signalflowgraph stdutil gnustl_shared sndfile

# For building without plugins, but with support for plugins that may depend on GNU STL, use:

LOCAL_SHARED_LIBRARIES += c++_shared sndfile
LOCAL_STATIC_LIBRARIES += csound_json
#LOCAL_STATIC_LIBRARIES += sndfile

# Prevents stripping needed exports from the shared library.

cmd-strip :=

CSOUND_ANDROID_C_INCLUDES := $(LOCAL_C_INCLUDES)
CSOUND_ANDROID_CFLAGS := $(LOCAL_CFLAGS)
include $(BUILD_SHARED_LIBRARY)

# Keep JSON number conversion out of the DSP code's fast-math settings.
include $(CLEAR_VARS)
LOCAL_MODULE := csound_json
LOCAL_SRC_FILES := $(CSOUND_SRC_ROOT)/OOps/json_ops.c \
                   $(CSOUND_SRC_ROOT)/third_party/yyjson/yyjson.c
LOCAL_C_INCLUDES := $(CSOUND_ANDROID_C_INCLUDES)
LOCAL_CFLAGS := $(CSOUND_ANDROID_CFLAGS) -fno-fast-math -fvisibility=hidden \
                -Dyyjson_api= -DYYJSON_DISABLE_UTILS=1 \
                -DYYJSON_DISABLE_INCR_READER=1
include $(BUILD_STATIC_LIBRARY)

$(call import-module,libsndfile-android/jni)
#$(call import-module,libstdutil/jni)
#$(call import-module,libfluidsynth/jni)
#$(call import-module,signalflowgraph/jni)
#$(call import-module,LuaCsound/jni)
