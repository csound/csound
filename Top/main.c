/*
    main.c: compilation and startup

    Copyright (C) 1991-2002 Barry Vercoe, John ffitch
    This file is part of Csound.
    The Csound Library is free software; you can redistribute it
    and/or modify it under the terms of the GNU Lesser General Public
    License as published by the Free Software Foundation; either
    version 2.1 of the License, or (at your option) any later version.
    Csound is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU Lesser General Public License for more details.
    You should have received a copy of the GNU Lesser General Public
    License along with Csound; if not, write to the Free Software
    Foundation, Inc., 31 Milk Street, #960789, Boston, MA, 02196, USA
*/

#include <ctype.h>
#include "csoundCore.h" /*                      MAIN.C          */
#include "soundio.h"
#include "csmodule.h"
#include "corfile.h"
#include "csound_module.h"
#include "soundfile.h"
#include "csound_orc.h"
#include "sread.h"

#include "cs_par_base.h"
// #include "cs_par_dispatch.h"

#if defined(CSOUND_WASI_REALTIME) && defined(CSOUND_WASI_BROWSER)
extern int csoundSupportsRealtime(void);
#endif

void input_message_async(CSOUND *csound, const char *message);
void allocate_message_queue(CSOUND *csound);
CS_NORETURN void dieu(CSOUND *, char *, ...);
int32_t argdecode(CSOUND *, int32_t, const char **);
int32_t init_pvsys(CSOUND *);
void print_benchmark_info(CSOUND *, const char *);
int32_t read_unified_file4(CSOUND *csound, CORFIL *csd);
uintptr_t kperf_thread(void *cs);
void csoundInputMessage(CSOUND *csound, const char *message);
int32_t csound_compile_orc(CSOUND *csound, const char *str,
                                 int32_t async);
#ifdef PARCS
void csp_barrier_alloc(CSOUND *, void **, int32_t);
#endif

void check_options(CSOUND *csound) {
#if !defined(__wasi__)
  const char *csrcname;
  const char *home_dir;
  FILE *csrc = NULL;
  void *fd = NULL;
  char *s = NULL;
  /* IV - Feb 17 2005 */
  csrcname = csoundGetEnv(csound, "CSOUND7RC");
  /* set but empty: no rc file at all, the working directory's included */
  if (csrcname != NULL && csrcname[0] == '\0')
    return;
  if (csrcname != NULL) {
    fd = csound->FileOpen(csound, &csrc, CSFILE_STD, csrcname, "r", NULL,
                          CSFTYPE_OPTIONS, 0);
    if (UNLIKELY(fd == NULL)) {
      csoundMessage(csound, Str("WARNING: cannot open csound7rc file %s\n"),
                    csrcname);
    } else {
      csound->Message(csound, Str("Reading options from $CSOUND7RC: %s\n"),
                      csrcname);
      s = csound->Strdup(csound, (char *)csrcname);
    }
  }
  if (fd == NULL && ((home_dir = csoundGetEnv(csound, "HOME")) != NULL &&
                     home_dir[0] != '\0')) {
    s = csound_concatenate_paths(csound, home_dir, ".csound7rc");
    fd = csound->FileOpen(csound, &csrc, CSFILE_STD, s, "r", NULL,
                          CSFTYPE_OPTIONS, 0);
    if (fd != NULL)
      csound->Message(csound, Str("Reading options from $HOME/.csound7rc\n"));
    // csound->Free(csound, s);
  }
  /* read global .csound7rc file (if exists) */
  if (fd != NULL) {
    CORFIL *cf = copy_to_corefile(csound, s, NULL, 0);
    corfile_rewind(cf);
    read_options(csound, cf, 0);
    corfile_rm(csound, &cf);
    csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
    csound->Free(csound, s);
  }
  /* check for .csound7rc in current directory */
  fd = csound->FileOpen(csound, &csrc, CSFILE_STD, ".csound7rc", "r", NULL,
                        CSFTYPE_OPTIONS, 0);
  if (fd != NULL) {
    CORFIL *cf = copy_to_corefile(csound, ".csound7rc", NULL, 0);
    corfile_rewind(cf);
    read_options(csound, cf, 0);
    csound->Message(csound,
                    Str("Reading options from local directory .csound7rc\n"));
    corfile_rm(csound, &cf);
    csound->FileClose(csound, fd, CSFILE_CLOSE_SYNC);
  }
#endif
}

static void put_sorted_score(CSOUND *csound, char *ss, FILE *ff) {
  char *p = ss;
  int32_t num, cnt;
  cs_double p2o, p2, p3o, p3, inst;
  while (*p != '\0') {
    switch (*p) {
    case 'f':
      fputc(*p, ff);
      sscanf(p + 1, "%d %" CS_DOUBLE_SCAN " %" CS_DOUBLE_SCAN "%n", &num, &p2o, &p2, &cnt);
      fprintf(ff, " %d %lg %lg ", num, p2o, p2);
      p += cnt + 1;
      break;
    case 'i':
    case 'd':
      fputc(*p, ff);
      if (*(p + 2) == '"') {
        fputc(' ', ff);
        fputc('"', ff);
        p += 3;
        while (*p != '"') {
          fputc(*p++, ff);
        }
        sscanf(p + 1, "%" CS_DOUBLE_SCAN " %" CS_DOUBLE_SCAN " %" CS_DOUBLE_SCAN " %" CS_DOUBLE_SCAN "%n", &p2o, &p2, &p3o, &p3, &cnt);
        fprintf(ff, "\" %lg %lg %lg %lg ", p2o, p2, p3o, p3);
        p += cnt + 1;
      } else {
        sscanf(p + 1, "%" CS_DOUBLE_SCAN " %" CS_DOUBLE_SCAN " %" CS_DOUBLE_SCAN " %" CS_DOUBLE_SCAN " %" CS_DOUBLE_SCAN "%n", &inst, &p2o, &p2, &p3o, &p3,
               &cnt);
        fprintf(ff, " %lg %lg %lg %lg %lg ", inst, p2o, p2, p3o, p3);
        p += cnt + 1;
      }
      break;
    default:
      csound->Message(csound, Str("Unknown score opcode %c(%.2x)\n"), *p, *p);
    case 's':
    case 'e':
    case 'w':
      break;
    }
    /* Others could be numbers or strings */
    while (1) {
      // printf("** p '%c'\n", *p);
      if (!strncmp(p, "0x", 2)) {
        sscanf(p, "%" CS_DOUBLE_SCAN "%n", &p3, &cnt);
        fprintf(ff, "%lg ", p3);
        p += cnt - 1;
      } else
        fputc(*p, ff);
      if (*p++ == '\n')
        break;
    }
  }
}

/* List only after decoding options, so every plugin option can take effect. */
static void list_if_requested(CSOUND *csound) {
  if (LIKELY(!csound->list_opcodes_request && !csound->list_structs_request))
    return;
  if (UNLIKELY(csoundLoadRequestedPlugins(csound) != CSOUND_SUCCESS))
    csound->LongJmp(csound, 1);
  if (csound->list_opcodes_request)
    list_opcodes(csound, csound->list_opcodes_request - 1);
  if (csound->list_structs_request)
    list_structs(csound);
  csound->LongJmp(csound, 0);
}

int32_t csoundSetCommandLineArgs(CSOUND *csound, int32_t argc,
                                 const char **argv)
{
  char **copy = NULL;
  size_t pointerBytes;
  size_t totalBytes;

  if (UNLIKELY(csound == NULL || argc < 0 || (argc > 0 && argv == NULL)))
    return CSOUND_ERROR;

  if (UNLIKELY((size_t) argc > SIZE_MAX / sizeof(char *)))
    return CSOUND_MEMORY;

  pointerBytes = (size_t) argc * sizeof(char *);
  totalBytes = pointerBytes;
  for (int32_t index = 0; index < argc; index++) {
    size_t length;

    if (UNLIKELY(argv[index] == NULL))
      return CSOUND_ERROR;
    length = strlen(argv[index]) + 1;
    if (UNLIKELY(length > SIZE_MAX - totalBytes))
      return CSOUND_MEMORY;
    totalBytes += length;
  }

  if (argc > 0) {
    char *destination;

    copy = (char **) csound->Malloc(csound, totalBytes);
    if (UNLIKELY(copy == NULL))
      return CSOUND_MEMORY;

    destination = (char *) copy + pointerBytes;
    for (int32_t index = 0; index < argc; index++) {
      size_t length = strlen(argv[index]) + 1;
      copy[index] = destination;
      memcpy(destination, argv[index], length);
      destination += length;
    }
  }

  if (csound->commandLineArgs != NULL)
    csound->Free(csound, csound->commandLineArgs);
  csound->commandLineArgs = copy;
  csound->commandLineArgCount = argc;
  return CSOUND_SUCCESS;
}

int32_t csoundGetCommandLineArgCount(CSOUND *csound)
{
  return csound != NULL ? csound->commandLineArgCount : 0;
}

const char *csoundGetCommandLineArg(CSOUND *csound, int32_t index)
{
  if (csound == NULL || index < 0 || index >= csound->commandLineArgCount)
    return NULL;
  return csound->commandLineArgs[index];
}

static int32_t compile_args(CSOUND *csound, int32_t argc, const char **argv);

 int32_t csoundCompile(CSOUND *csound, int32_t argc, const char **argv) {
  API_CALL call;
  jmp_buf *landing;
  int32_t n;

  /* Refuse a second compile before changing a started engine. */
  if (UNLIKELY(csound->engineStatus & CS_STATE_COMP)) {
    csound->Message(csound,
                    Str("Csound is already started, call csoundReset()\n"
                        "before starting again.\n"));
    return CSOUND_ERROR;
  }

  /* exitjmp, or, inside another call on this thread, a landing of its own */
  landing = api_call_nested(csound, &call);
  if ((n = setjmp(*landing)) != 0)
    n = ((n - CSOUND_EXITJMP_SUCCESS) | CSOUND_EXITJMP_SUCCESS);
  else
    n = compile_args(csound, argc, argv);
  api_call_nested_end(&call);
  return n;
}

static int32_t compile_args(CSOUND *csound, int32_t argc, const char **argv) {
  OPARMS *O = csound->oparms;
  char *s;
  FILE *xfile = NULL;
  int32_t n;
  volatile int32_t csdFound = 0;
  volatile int32_t ac = argc;
  char *fileDir;
  volatile int32_t compiledOk = 0;

  argc = ac;

  if (UNLIKELY(--argc <= 0)) {
    dieu(csound, Str("insufficient arguments\n"));
  }
  /* command line: allow orc/sco/csd name */
  csound->orcname_mode = 0; /* 0: normal, 1: ignore, 2: fail */
  if (UNLIKELY(argdecode(csound, argc, argv) == 0))
    csound->LongJmp(csound, 1);
  /* do not allow orc/sco/csd name in .csound7rc */
  csound->orcname_mode = 2;
  if(!csound->options_checked) {
    check_options(csound);
    csound->options_checked = 1;
  }
  if (csound->delayederrormessages) {
    if (O->msglevel > 8)
      csound->Warning(csound, "%s\n", csound->delayederrormessages);
    csound->Free(csound, csound->delayederrormessages);
    csound->delayederrormessages = NULL;
  }
  list_if_requested(csound);

  /* check for CSD file */
  if (csound->orchname == NULL) {
    if (csound->info_message_request) {
      // Do not reset flag, it forces performance output in cases where it is not desired
      // csound->info_message_request = 0;  
      csound->LongJmp(csound, 1);
    } else if (UNLIKELY(csound->oparms->daemon == 0))
      dieu(csound, Str("no orchestra name\n"));

  } else if (csound->use_only_orchfile == 0 &&
             (csound->scorename == NULL || csound->scorename[0] == (char)0) &&
             csound->orchname[0] != '\0') {
    /* FIXME: allow orc/sco/csd name in CSD file: does this work ? */
    csound->orcname_mode = 0;
    if (!(O->msglevel == 16) && (O->msglevel || O->odebug))
      csound->Message(csound, Str("Reading CSD file:  %s\n"), csound->orchname);

    /* Add directory of CSD file to search paths before orchname gets
     * replaced with temp orch name if default paths is enabled */
    if (!O->noDefaultPaths) {
      fileDir = csound_get_directory_for_path(csound, csound->orchname);
      csoundAppendEnv(csound, "SADIR", fileDir);
      csoundAppendEnv(csound, "SSDIR", fileDir);
      csoundAppendEnv(csound, "INCDIR", fileDir);
      csoundAppendEnv(csound, "MFDIR", fileDir);
      csound->Free(csound, fileDir);
    }

    if (csound->orchname != NULL) {
      MODULE_STATE *state = csoundGetModuleState(csound);
      csound->Free(csound, state->csd_source);
      state->csd_source = NULL;
      csound->csdname = csound->orchname; /* save original CSD name */
      {
        CORFIL *cf = copy_to_corefile(csound, csound->csdname, NULL, 0);
        if (UNLIKELY(cf == NULL)) {
          csound->Die(csound, Str("Reading CSD failed (%s)... stopping\n"),
                      strerror(errno));
        }
        corfile_rewind(cf);
        if (UNLIKELY(!read_unified_file4(csound, cf))) {
          /* It has said why: errno is left from something else. */
          csound->Die(csound, Str("Reading CSD failed... stopping\n"));
        }
        /* cf is deleted in read_unified_file4 */
      }
      csdFound = 1;
    }
  }

  /* IV - Feb 19 2005: run a second pass of argdecode so that */
  /* command line options override CSD options */
  /* this assumes that argdecode is safe to run multiple times */
  csound->orcname_mode = 1;      /* ignore orc/sco name */
  argdecode(csound, argc, argv); /* should not fail this time */
  list_if_requested(csound); /* requested in <CsOptions> */
  if(csound->print_version == 1) {
     print_csound_version(csound);
  }
  /* Neither <CsInstruments> nor <CsOptions> gave an orchestra. The CSD is
     not one itself, and only daemon mode starts without one. */
  if (csdFound && csound->orchstr == NULL &&
      (csound->orchname == NULL || csound->orchname == csound->csdname)) {
    if (UNLIKELY(!O->daemon))
      csound->Die(csound, Str("No orchestra: CSD file %s has no "
                              "<CsInstruments>\n"), csound->csdname);
    csound->orchname = NULL;
  }
  
  /* some error checking */
  if (UNLIKELY(csound->stdin_assign_flg &&
               (csound->stdin_assign_flg & (csound->stdin_assign_flg - 1)) !=
                   0)) {
    csound->Die(csound, Str("error: multiple uses of stdin\n"));
  }
  if (UNLIKELY(csound->stdout_assign_flg &&
               (csound->stdout_assign_flg & (csound->stdout_assign_flg - 1)) !=
                   0)) {
    csound->Die(csound, Str("error: multiple uses of stdout\n"));
  }
  /* done parsing csound7rc, CSD, and command line options */

  if (csound->scorename == NULL && csound->scorestr == NULL) {
    /* No scorename yet */
    if (csound->scstr == NULL) // if score not given in --events=
      csound->Message(csound, Str("scoreless operation\n"));
    csound->scorestr = corfile_create_r(csound, "\n\n\ne\n#exit\n");
    corfile_flush(csound, csound->scorestr);
    if (O->RTevents)
      csound->Message(csound, Str("realtime performance using dummy "
                                  "numeric scorefile\n"));
  } else if (!csdFound && !O->noDefaultPaths) {
    /* Add directory of SCO file to search paths*/
    fileDir = csound_get_directory_for_path(csound, csound->scorename);
    csoundAppendEnv(csound, "SADIR", fileDir);
    csoundAppendEnv(csound, "SSDIR", fileDir);
    csoundAppendEnv(csound, "MFDIR", fileDir);
    csound->Free(csound, fileDir);
  }

  /* Add directory of ORC file to search paths*/
  if (!csdFound && !O->noDefaultPaths) {
    fileDir = csound_get_directory_for_path(csound, csound->orchname);
    csoundAppendEnv(csound, "SADIR", fileDir);
    csoundAppendEnv(csound, "SSDIR", fileDir);
    csoundAppendEnv(csound, "MFDIR", fileDir);
    csound->Free(csound, fileDir);
  }

  if (csound->orchstr == NULL && csound->orchname) {
    /*  does not deal with search paths */
    csound->Message(csound, Str("orchname:  %s\n"), csound->orchname);
    csound->orcLineOffset = 1; /* Guess -- JPff */
    csound->orchstr = copy_to_corefile(csound, csound->orchname, NULL, 0);
    if (UNLIKELY(csound->orchstr == NULL))
      csound->Die(csound, Str("main: failed to open input file - %s\n"),
                  csound->orchname);
    corfile_puts(csound, "\n#exit\n", csound->orchstr);
    corfile_putc(csound, '\0', csound->orchstr);
    corfile_putc(csound, '\0', csound->orchstr);
    corfile_rewind(csound->orchstr);
    // csound->orchname = NULL;
  } 

  if(csound->orchname  && strcmp(csound->orchname, "cmd-string") == 0) {
     corfile_puts(csound, "\n#exit\n", csound->orchstr);
     corfile_putc(csound, '\0', csound->orchstr);
     corfile_putc(csound, '\0', csound->orchstr);
     corfile_rewind(csound->orchstr);
   }       
         
  if (csound->xfilename != NULL)
    csound->Message(csound, "xfilename: %s\n", csound->xfilename);

  csoundLoadExternals(csound); /* load plugin opcodes */
  /* VL: added this also to csoundReset() in csound.c   */
  if (csoundInitModules(csound) != 0)
    csound->LongJmp(csound, 1);

  if (!(O->msglevel == 16) && (O->msglevel || O->odebug))
      csound->Message(csound, Str("Compiling Csound code...\n"));

  if (UNLIKELY(csound_compile_orc(csound, NULL, 0) != 0)) {
    if (csound->oparms->daemon != 1 && (csdFound || csound->orchname != NULL))
      csoundDie(csound, Str("\t ... failed to compile code.\n"));
    else {
      if (csound->oparms->daemon == 1)
        csound->Warning(csound, Str("\t ... daemon mode, no instruments.\n"));
    }
  } else {
    compiledOk = 1;
  }
  csound->modules_loaded = 1;

  s = csoundQueryGlobalVariable(csound, "_RTMIDI");
  if (csound->enableHostImplementedMIDIIO == 1) {
    if (s) {
      strcpy(s, "hostbased");
    }
    csoundSetConfigurationVariable(csound, "rtmidi", "hostbased");
  }
  if (!(O->msglevel == 16) && (O->msglevel || O->odebug))
   csound->Message(csound, Str("\t ...done\n"));
  print_benchmark_info(csound, Str("end of code compilation"));

  if (csound->scorename != NULL &&
      (n = (int32_t)strlen(csound->scorename)) >
          4 && /* if score ?.srt or ?.xtr */
      (!strcmp(csound->scorename + (n - 4), ".srt") ||
       !strcmp(csound->scorename + (n - 4), ".xtr"))) {
    csound->Message(csound, Str("using previous %s\n"), csound->scorename);
    corfile_rm(csound, &csound->scstr);
    csound->scstr = copy_to_corefile(csound, csound->scorename, NULL, 0);
    if (UNLIKELY(csound->scstr == NULL))
      csoundDie(csound, Str("cannot open scorefile %s\n"), csound->scorename);
  } else {
    // sortedscore = NULL;
    if (csound->scorestr == NULL) {
      csound->scorestr = copy_to_corefile(csound, csound->scorename, NULL, 1);
      if (UNLIKELY(csound->scorestr == NULL))
        csoundDie(csound, Str("cannot open scorefile %s\n"), csound->scorename);
    }

    if (O->odebug) {
      csound->Message(csound, Str("Sorting score ...\n"));
    }
    // printf("score:\n%s", corfile_current(csound->scorestr));
    /* after --events= or an earlier compile, this score joins that one */
    scsortstr(csound, csound->scorestr);
    scsortstr_merge(csound);
    // printf("*** keep_tmp = %d\n", csound->keep_tmp);
    if (csound->keep_tmp) {
      FILE *ff = fopen("score.srt", "w");
      if (UNLIKELY(ff == NULL)) {
        csound->Warning(csound, Str("cannot open score.srt for writing\n"));
      } else {
        if (csound->keep_tmp == 1)
          fputs(corfile_body(csound->scstr), ff);
        else
          put_sorted_score(csound, corfile_body(csound->scstr), ff);
        fclose(ff);
      }
    }
  }
  if (csound->xfilename != NULL) { /* optionally extract */
    if (UNLIKELY(!(xfile = fopen(csound->xfilename, "r"))))
      csoundDie(csound, Str("cannot open extract file %s\n"), csound->xfilename);
    csoundNotifyFileOpened(csound, csound->xfilename, CSFTYPE_EXTRACT_PARMS, 0,
                           0);
    if (O->odebug)
      csound->Message(csound, Str("  ... extracting ...\n"));
    scxtract(csound, csound->scstr, xfile);
    fclose(xfile);
  }
  if (O->odebug) {
    csound->Message(csound, Str("\t... done\n"));
  }
  if (O->odebug)
    print_benchmark_info(csound, Str("end of score sort"));
  if (O->syntaxCheckOnly) {
    csound->Message(csound, Str("Syntax check completed.\n"));
    // return CSOUND_EXITJMP_SUCCESS;
    if (compiledOk)
      return CSOUND_EXITJMP_SUCCESS;
    return CSOUND_ERROR;
  }
  csound->print_version = 0;
  return CSOUND_SUCCESS;
}

static int32_t compile_csd_txt(CSOUND *csound, const char *csd_text,
                               char *csd_name, int32_t async) {
  int32_t res = read_unified_file4(csound, corfile_create_r(csound, csd_text));
  int32_t scoreErrCnt;
  if (LIKELY(res)) {
    csound->csdname = csd_name;
    csound->orchname = NULL;
    if (UNLIKELY(csound->orchstr == NULL)) {
      csoundErrorMsg(csound, Str("No orchestra: CSD file %s has no "
                                 "<CsInstruments>\n"), csd_name);
      if (csound->scorestr != NULL)
        corfile_rm(csound, &csound->scorestr);
      return CSOUND_ERROR;
    }

    res = csound_compile_orc(csound, NULL, async);
    if (res == CSOUND_SUCCESS) {
      /* Before the start, the first score sorted is the one played, and a
         later one joins it. An async compile's orchestra waits in the queue
         for the performance, and its score follows it there as realtime
         events, as a started engine's does: in the score played, its notes
         would come before their instruments. */
      if ((csound->engineStatus & CS_STATE_COMP) != 0 ||
          (csound->scstr != NULL && async)) {
          char *sorted = NULL;
          scoreErrCnt = csound->inerrcnt;
          if (csound->scorestr != NULL) /* with no score, nothing is queued */
            sorted = scsortstr_events(csound, csound->scorestr);
          if (UNLIKELY(csound->inerrcnt > scoreErrCnt)) {
            csound->Free(csound, sorted);
            return CSOUND_ERROR;
          }
          if (sorted) {
            if (csound->oparms->odebug)
              csound->Message(
                  csound, Str("Real-time score events (engineStatus: %d).\n"),
                  csound->engineStatus);
            if(async)
            input_message_async(csound, (const char *) sorted);
            else csoundInputMessage(csound, (const char *) sorted);
          }
          /* Here scsortstr_events returns a copy of its own, and both of
             those take theirs. */
          csound->Free(csound, sorted);
      } else {
        const int32_t later = csound->scstr != NULL;
        if (csound->scorestr == NULL) {
          csound->scorestr = corfile_create_w(csound);
          corfile_puts(csound, "\n\n\ne\n#exit\n", csound->scorestr);
        }
        scoreErrCnt = csound->inerrcnt;
        scsortstr(csound, csound->scorestr);
        if (UNLIKELY(csound->inerrcnt > scoreErrCnt)) {
          if (later) /* a later score with an error is refused */
            scsortstr_forget(csound);
          return CSOUND_ERROR;
        }
        if (csound->oparms->odebug)
          csound->Message(csound,
                          Str("Compiled score "
                              "(engineStatus: %d).\n"),
                          csound->engineStatus);
      }
    } else if (csound->scorestr != NULL) {
      corfile_rm(csound, &csound->scorestr);
    }
    return res;
  } else
    return CSOUND_ERROR;
}

int32_t csoundCompileCSD(CSOUND *csound, const char *str, int32_t mode, int32_t async) {
  CORFIL *volatile input = NULL;
  char *volatile name = NULL;
  MODULE_STATE *state = csoundGetModuleState(csound);
  char *old_source = state->csd_source;
  char *old_csdname = csound->csdname;
  char *old_orchname = csound->orchname;
  int32_t result;
  API_CALL call;
  api_call_begin(csound, &call);

  /* Score errors must return to this active API call, not an earlier one. */
  if ((result = setjmp(call.target)) != 0) {
    sread_abandon(csound);
    result = (result - CSOUND_EXITJMP_SUCCESS) | CSOUND_EXITJMP_SUCCESS;
  } else if (mode == 0) {
    char *opened_name = NULL;
    input = copy_to_corefile_with_name(csound, str, NULL, 0, &opened_name);
    result = CSOUND_ERROR;
    if (input != NULL) {
      name = opened_name;
      state->csd_source = csoundSourcePath(csound, opened_name);
      result = compile_csd_txt(csound, input->body, name, async);
    }
  } else {
    name = csoundStrdup(csound, "*string*");
    state->csd_source = NULL;
    result = compile_csd_txt(csound, str, name, async);
  }
  if (result == CSOUND_SUCCESS) {
    csound->Free(csound, old_csdname);
    csound->Free(csound, old_source);
  } else {
    /* A failed request cannot change the base of subsequent imports. */
    if (state->csd_source != old_source)
      csound->Free(csound, state->csd_source);
    state->csd_source = old_source;
    csound->csdname = old_csdname;
    csound->orchname = old_orchname;
    csound->Free(csound, name);
  }
  if (input != NULL) {
    CORFIL *file = input;
    corfile_rm(csound, &file);
  }
  api_call_end(&call);
  return result;
}

extern int32_t playopen_dummy(CSOUND *, const csRtAudioParams *parm);
extern void rtplay_dummy(CSOUND *, const cs_float *outBuf, int32_t nbytes);
extern int32_t recopen_dummy(CSOUND *, const csRtAudioParams *parm);
extern int32_t rtrecord_dummy(CSOUND *, cs_float *inBuf, int32_t nbytes);
extern void rtclose_dummy(CSOUND *);
extern int32_t audio_dev_list_dummy(CSOUND *, CS_AUDIODEVICE *, int32_t);
extern int32_t midi_dev_list_dummy(CSOUND *csound, CS_MIDIDEVICE *list,
                                   int32_t isOutput);
extern int32_t DummyMidiInOpen(CSOUND *csound, void **userData,
                               const char *devName);
extern int32_t DummyMidiRead(CSOUND *csound, void *userData, unsigned char *buf,
                             int32_t nbytes);
extern int32_t DummyMidiOutOpen(CSOUND *csound, void **userData,
                                const char *devName);
extern int32_t DummyMidiWrite(CSOUND *csound, void *userData,
                              const unsigned char *buf, int32_t nbytes);

static int32_t start_csound(CSOUND *csound);

 int32_t csoundStart(CSOUND *csound) // DEBUG
{
  API_CALL call;
  jmp_buf *landing;
  int32_t n;

  /* Refuse a started engine before reading its rc file or changing options. */
  if (UNLIKELY(csound->engineStatus & CS_STATE_COMP)) {
    csound->Message(csound,
                    Str("Csound is already started, call csoundReset()\n"
                        "before starting again.\n"));
    return CSOUND_ERROR;
  }

  /* The rc file and the plugins below can stop Csound, which jumps to
     exitjmp: this call owns it from here, or, inside another call on this
     thread, a landing of its own does. */
  landing = api_call_nested(csound, &call);
  if ((n = setjmp(*landing)) == 0) {
    n = start_csound(csound);
    api_call_nested_end(&call);
    return n;
  }
  api_call_nested_end(&call);
  if (csound->engineStatus & CS_STATE_COMP) /* in the engine's start */
    csound->engineStatus |= CS_STATE_START_FAILED;
  return ((n - CSOUND_EXITJMP_SUCCESS) | CSOUND_EXITJMP_SUCCESS);
}

static int32_t start_csound(CSOUND *csound)
{
  OPARMS *O = csound->oparms;
  int32_t n;

  // Always print version, unless this was supressed
  // or already printed
  // (print_version is set to 1 by default)
  if(csound->print_version == 1) {
    print_csound_version(csound);
    csound->print_version = 0;
  }

  /* if a CSD was not used and options were not checked, check options */
  if (csound->csdname == NULL && !csound->options_checked) {
    check_options(csound);
  }
  if (csound->preserve_subnormals) CSOUND_PRESERVE_SUBNORMALS();

#if defined(CSOUND_WASI_REALTIME) && defined(CSOUND_WASI_BROWSER)
  /* Enforce the host limit even when options were set through native state. */
  if (O->realtime && !csoundSupportsRealtime()) {
    csound->Message(csound,
                   Str("--realtime ignored: this browser host has no worker pool; "
                       "using synchronous mode\n"));
    O->realtime = 0;
  }
#endif

  { /* test for dummy module request */
    char *s;
    if ((s = csoundQueryGlobalVariable(csound, "_RTAUDIO")) != NULL)
      if (strcmp(s, "null") == 0 || strcmp(s, "Null") == 0 ||
          strcmp(s, "NULL") == 0) {
        csound->Message(csound, Str("setting dummy interface\n"));
        csound->SetPlayopenCallback(csound, playopen_dummy);
        csound->SetRecopenCallback(csound, recopen_dummy);
        csound->SetRtplayCallback(csound, rtplay_dummy);
        csound->SetRtrecordCallback(csound, rtrecord_dummy);
        csound->SetRtcloseCallback(csound, rtclose_dummy);
        csound->SetAudioDeviceListCallback(csound, audio_dev_list_dummy);
      }

    /* and midi */
    if (csound->enableHostImplementedMIDIIO == 0) {
      if ((s = csoundQueryGlobalVariable(csound, "_RTMIDI")) != NULL)
        if (strcmp(s, "null") == 0 || strcmp(s, "Null") == 0 ||
            strcmp(s, "NULL") == 0) {
          csound->SetMIDIDeviceListCallback(csound, midi_dev_list_dummy);
          csound->SetExternalMidiInOpenCallback(csound, DummyMidiInOpen);
          csound->SetExternalMidiReadCallback(csound, DummyMidiRead);
          csound->SetExternalMidiInCloseCallback(csound, NULL);
          csound->SetExternalMidiOutOpenCallback(csound, DummyMidiOutOpen);
          csound->SetExternalMidiWriteCallback(csound, DummyMidiWrite);
          csound->SetExternalMidiOutCloseCallback(csound, NULL);
        }
    } else {
      s = csoundQueryGlobalVariable(csound, "_RTMIDI");
      if (s)
        strcpy(s, "hostbased");
      csoundSetConfigurationVariable(csound, "rtmidi", "hostbased");
    }
  }

  /* VL 30-12-12 csoundInitModules is always called here now to enable
     Csound to start without calling csoundCompile, but directly from
     csoundCompileOrc() and csoundReadSco()
  */
  if (csound->modules_loaded == 0) {
    csoundLoadExternals(csound); /* load plugin opcodes */
    if (csoundInitModules(csound) != 0)
      csound->LongJmp(csound, 1);
    csound->modules_loaded = 1;
  }
  if (csound->instr0 == NULL) { /* compile empty code to create instr0 */
    if (UNLIKELY(csound_compile_orc(csound, "", 0) != CSOUND_SUCCESS
                 || csound->instr0 == NULL)) {
      return CSOUND_ERROR;
    }
  }

  /* if sound file type is still not known, check SFOUTYP */
  if (O->filetyp <= 0) {
    const char *envoutyp;
    envoutyp = csoundGetEnv(csound, "SFOUTYP");
    if (envoutyp != NULL && envoutyp[0] != '\0') {
      if (strcmp(envoutyp, "AIFF") == 0)
        O->filetyp = TYP_AIFF;
      else if (strcmp(envoutyp, "WAV") == 0 || strcmp(envoutyp, "WAVE") == 0)
        O->filetyp = TYP_WAV;
      else if (strcmp(envoutyp, "IRCAM") == 0)
        O->filetyp = TYP_IRCAM;
      else if (strcmp(envoutyp, "RAW") == 0)
        O->filetyp = TYP_RAW;
      else {
        dieu(csound, Str("%s not a recognised SFOUTYP env setting\n"), envoutyp);
      }
    } else
#if !defined(__MACH__)
      O->filetyp = TYP_WAV; /* default to WAV if even SFOUTYP is unset */
#else
      O->filetyp = TYP_AIFF; /* ... or AIFF on the Mac */
#endif
  }
  if (O->Linein || O->Midiin || O->FMidiin)
    O->RTevents = 1;
  if (O->filetyp != TYP_RAW)
    O->rewrt_hdr = 0; /* cannot rewrite header of headerless file */
  /* VL 9 04 15: these not need occur jointly anymore */
  /*
    if (O->sr_override || O->kr_override) {
    if (!O->sr_override || !O->kr_override)
      dieu(csound, Str("srate and krate overrides must occur jointly"));
      } */
  if (!O->outformat)         /* if no audioformat yet  */
    O->outformat = AE_SHORT; /*  default to short_ints */
  O->sndfileSampleSize = sndfileSampleSize(FORMAT2SF(O->outformat));
  O->informat = O->outformat; /* informat default */

#if defined(__wasi__)
  O->numThreads = 1;
#endif

#ifdef PARCS
  if (O->numThreads > 1) {
    int32_t i;
    THREADINFO *current = NULL;
    csound->Message(csound, Str("multicore performance "
                    "with %d threads\n"), O->numThreads);
#ifdef PARCS_USE_LOCK_BARRIER
    csp_barrier_alloc(csound, &(csound->barrier1), O->numThreads);
#else
    PERF_ATOMIC_SET(csound->parflag, 0);
    csound->taskflag = (int32_t *) csound->Calloc(csound,
                                                 sizeof(int32_t)
                                                  *O->numThreads);
#endif
    csp_barrier_alloc(csound, &(csound->barrier2), O->numThreads);
    PERF_ATOMIC_SET(csound->multiThreadedComplete, 0);

    for (i = 1; i < O->numThreads; i++) {
      THREADINFO *t = csound->Malloc(csound, sizeof(THREADINFO));
      PARCS_WORKER_ARG *arg =
          csound->Malloc(csound, sizeof(PARCS_WORKER_ARG));
      if (UNLIKELY(t == NULL || arg == NULL)) {
        if (t != NULL) csound->Free(csound, t);
        if (arg != NULL) csound->Free(csound, arg);
        csound->Die(csound, Str("Failed to allocate PARCS thread info\n"));
      }
      arg->csound = csound;
      arg->index = i;

      t->threadId = csound->CreateThread(&kperf_thread, (void *)arg);
      if (UNLIKELY(t->threadId == NULL)) {
        csound->Free(csound, arg);
      }
      t->next = NULL;

      if (current == NULL) {
        csound->multiThreadedThreadInfo = t;
      } else {
        current->next = t;
      }
      current = t;
    }
    csound->WaitBarrier(csound->barrier2);
  }
#endif
  scsortstr_merge(csound); /* the scores sorted after the first join it */
  csound->engineStatus |= CS_STATE_COMP;
  if (csound->oparms->daemon > 1)
    csoundUDPServerStart(csound, csound->oparms->daemon);

  allocate_message_queue(csound); /* if de-alloc by reset */

  n = start_engine(csound);
  if (UNLIKELY(n != CSOUND_SUCCESS))
    csound->engineStatus |= CS_STATE_START_FAILED;
  return n;
}
