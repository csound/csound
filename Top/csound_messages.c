/*
    csound_rtio.c: engine messages

    Copyright (C) 2025 The Csound Developers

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
#include "csoundCore.h"
#include "csound_message_callbacks.h"

extern void (*msgcallback_)(CSOUND *, int32_t, const char *, va_list);
void score_read_unwind(CSOUND *csound);

#if defined(_MSC_VER)
#define MSG_DEFER_LOCAL __declspec(thread)
#elif defined(BARE_METAL)
#define MSG_DEFER_LOCAL
#else
#define MSG_DEFER_LOCAL _Thread_local
#endif

#define MSG_DEFER_SLOTS 4
#define MSG_DEFER_SIZE 256

typedef struct {
  CSOUND *csound;
  int32_t attr;
  char text[MSG_DEFER_SIZE];
} msg_defer_entry_t;

static MSG_DEFER_LOCAL int32_t msg_defer_depth;
static MSG_DEFER_LOCAL int32_t msg_defer_count;
static MSG_DEFER_LOCAL msg_defer_entry_t msg_defer_entries[MSG_DEFER_SLOTS];

void message_defer_begin(void)
{
  if (msg_defer_depth == 0)
    msg_defer_count = 0;
  msg_defer_depth++;
}

void message_defer_end(void)
{
  msg_defer_entry_t entries[MSG_DEFER_SLOTS];
  int32_t count;
  if (msg_defer_depth == 0)
    return;
  msg_defer_depth--;
  if (msg_defer_depth != 0)
    return;
  count = msg_defer_count;
  msg_defer_count = 0;
  if (count > MSG_DEFER_SLOTS)
    count = MSG_DEFER_SLOTS;
  memcpy(entries, msg_defer_entries, sizeof(msg_defer_entry_t) * (size_t) count);
  for (int32_t i = 0; i < count; i++)
    csoundMessageS(entries[i].csound, entries[i].attr, "%s", entries[i].text);
}

int32_t message_defer_depth(void)
{
  return msg_defer_depth;
}

void message_defer_reset(void)
{
  msg_defer_depth = 0;
  msg_defer_count = 0;
}

/* A jump skipped the end of a deferral scope: restore the depth saved by the
   jump's guard and deliver the messages it had queued. The caller must have
   released the line-event lock and restored the enclosing API state first. */
void message_defer_restore(int32_t depth)
{
  msg_defer_entry_t entries[MSG_DEFER_SLOTS];
  int32_t count;
  if (msg_defer_depth <= depth)
    return;
  count = msg_defer_count;
  if (count > MSG_DEFER_SLOTS)
    count = MSG_DEFER_SLOTS;
  memcpy(entries, msg_defer_entries, sizeof(msg_defer_entry_t) * (size_t) count);
  msg_defer_depth = depth;
  msg_defer_count = 0;
  for (int32_t i = 0; i < count; i++)
    csoundMessageS(entries[i].csound, entries[i].attr, "%s", entries[i].text);
}

void csoundDefaultMessageCallback(CSOUND *csound, int32_t attr,
                                         const char *format, va_list args) {
#if defined(WIN32)
  switch (attr & CSOUNDMSG_TYPE_MASK) {
  case CSOUNDMSG_ERROR:
  case CSOUNDMSG_WARNING:
  case CSOUNDMSG_REALTIME:
  case CSOUNDMSG_INFO:
    vfprintf(stderr, format, args);
    break;
  default:
    vfprintf(stdout, format, args);
  }
#else
  int flag  = 0;
  FILE *fp = stderr;
  if ((attr & CSOUNDMSG_TYPE_MASK) == CSOUNDMSG_STDOUT)
    fp = stdout;
  if (!attr || !csound->enableMsgAttr) {
    vfprintf(fp, format, args);
    return;
  }
  if ((attr & CSOUNDMSG_TYPE_MASK) == CSOUNDMSG_ORCH)
    if (attr & CSOUNDMSG_BG_COLOR_MASK) {
      flag = 1;
      fprintf(fp, "\033[4%cm", ((attr & 0x70) >> 4) + '0');
    }

  if (attr & CSOUNDMSG_FG_ATTR_MASK) {
    flag = 1;
    if (attr & CSOUNDMSG_FG_BOLD)
      fprintf(fp, "\033[1m");
    if (attr & CSOUNDMSG_FG_UNDERLINE)
      fprintf(fp, "\033[4m");
  }
  if (attr & CSOUNDMSG_FG_COLOR_MASK) {
    fprintf(fp, "\033[3%cm", (attr & 7) + '0');
    flag = 1;
  }
  vfprintf(fp, format, args);
  if(flag) fprintf(fp, "\033[m");
#endif
}

 void csoundSetDefaultMessageCallback(void (*csoundMessageCallback)(
    CSOUND *csound, int32_t attr, const char *format, va_list args)) {
  if (csoundMessageCallback) {
    msgcallback_ = csoundMessageCallback;
  } else {
    msgcallback_ = csoundDefaultMessageCallback;
  }
}

 void csoundSetMessageStringCallback(
    CSOUND *csound,
    void (*csoundMessageStrCallback)(CSOUND *csound, int32_t attr,
                                     const char *str)) {

  if (csoundMessageStrCallback) {
    csoundStoreMessageStringCallback(csound, csoundMessageStrCallback);
    csoundStoreMessageCallback(csound, NULL);
  }
}

 void csoundSetMessageCallback(
    CSOUND *csound,
    void (*csoundMessageCallback)(CSOUND *csound, int32_t attr,
                                  const char *format, va_list args)) {
  /* Protect against a null callback. */
  if (csoundMessageCallback) {
    csoundStoreMessageCallback(csound, csoundMessageCallback);
  } else {
    csoundStoreMessageCallback(csound, csoundDefaultMessageCallback);
  }
}

 void csoundMessageV(CSOUND *csound, int32_t attr, const char *format,
                           va_list args) {
  if (!(csound->oparms->msglevel & CS_NOMSG)) {
    if (msg_defer_depth > 0) {
      if (msg_defer_count < MSG_DEFER_SLOTS) {
        msg_defer_entry_t *entry = &msg_defer_entries[msg_defer_count++];
        entry->csound = csound;
        entry->attr = attr;
        vsnprintf(entry->text, sizeof(entry->text), format, args);
      }
      return;
    }
    CSOUND_MESSAGE_CALLBACK callback = csoundLoadMessageCallback(csound);
    if (callback) {
      callback(csound, attr, format, args);
    } else {
      CSOUND_MESSAGE_STRING_CALLBACK stringCallback =
          csoundLoadMessageStringCallback(csound);
      /* Cleanup may restore the callbacks while formatting. Keep the selected
         callback, and drop a message if the two loads cross that transition. */
      if (stringCallback) {
        char message[MAX_MESSAGE_STR];
        vsnprintf(message, sizeof(message), format, args);
        stringCallback(csound, attr, message);
      }
    }
  }
}

 void csoundMessage(CSOUND *csound, const char *format, ...) {
  va_list args;
  va_start(args, format);
  csoundMessageV(csound, 0, format, args);
  va_end(args);
}

 void csoundMessageS(CSOUND *csound, int32_t attr, const char *format,
                           ...) {
  va_list args;
  va_start(args, format);
  csoundMessageV(csound, attr, format, args);
  va_end(args);
}

void csoundDie(CSOUND *csound, const char *msg, ...) {
  va_list args;
  va_start(args, msg);
  csound->ErrMsgV(csound, (char *)0, msg, args);
  va_end(args);
  score_read_unwind(csound); /* a refused score is no performance error */
  PERF_ATOMIC_ADD(csound->perferrcnt, 1);
  csound->LongJmp(csound, 1);
}

void csoundWarning(CSOUND *csound, const char *msg, ...) {
  va_list args;
  if (!(csound->oparms_.msglevel & CS_WARNMSG))
    return;
  csoundMessageS(csound, CSOUNDMSG_WARNING, Str("warning: "));
  va_start(args, msg);
  csoundMessageV(csound, CSOUNDMSG_WARNING, msg, args);
  va_end(args);
}

void csoundDebugMsg(CSOUND *csound, const char *msg, ...) {
  va_list args;
  if (!(csound->oparms_.odebug & (~CS_NOQQ)) ||
        csoundGetDebug(csound) < 99)
    return;
  va_start(args, msg);
  csoundMessageV(csound, 0, msg, args);
  va_end(args);
}

void csoundErrorMsg(CSOUND *csound, const char *msg, ...) {
  va_list args;
  va_start(args, msg);
  csoundMessageV(csound, CSOUNDMSG_ERROR, msg, args);
  va_end(args);
}

void csoundErrMsgV(CSOUND *csound, const char *hdr, const char *msg,
                   va_list args) {
  if (hdr != NULL)
    csound->MessageS(csound, CSOUNDMSG_ERROR, "%s", hdr);
  csoundMessageV(csound, CSOUNDMSG_ERROR, msg, args);
}

void csoundErrorMsgS(CSOUND *csound, int32_t attr, const char *msg, ...) {
  va_list args;

  va_start(args, msg);
  csoundMessageV(csound, CSOUNDMSG_ERROR | attr, msg, args);
  va_end(args);
}

 void csoundSetMessageLevel(CSOUND *csound, int32_t messageLevel) {
  csound->oparms_.msglevel = messageLevel;
}

 int32_t csoundGetMessageLevel(CSOUND *csound) {
  return csound->oparms_.msglevel;
}


typedef struct csMsgStruct_ {
  struct csMsgStruct_ *nxt;
  int32_t attr;
  char s[1];
} csMsgStruct;

typedef struct csMsgBuffer_ {
  void *mutex_;
  csMsgStruct *firstMsg;
  csMsgStruct *lastMsg;
  int32_t msgCnt;
  char *buf;
} csMsgBuffer;

// callback for storing messages in the buffer only
static void csoundMessageBufferCallback_1_(CSOUND *csound, int32_t attr,
                                           const char *fmt, va_list args);

// callback for writing messages to the buffer, and also stdout/stderr
static void csoundMessageBufferCallback_2_(CSOUND *csound, int32_t attr,
                                           const char *fmt, va_list args);

/**
 * Creates a buffer for storing messages printed by Csound.
 * Should be called after creating a Csound instance. The buffer
 * should be freed by calling csoundDestroyMessageBuffer() before
 * deleting the Csound instance.
 * If 'toStdOut' is non-zero, the messages are also printed to
 * stdout and stderr (depending on the type of the message),
 * in addition to being stored in the buffer.
 */

void  csoundCreateMessageBuffer(CSOUND *csound, int32_t toStdOut) {
  csMsgBuffer *pp;
  size_t nBytes;

  pp = (csMsgBuffer *)csound->message_buffer;
  if (pp) {
    csoundDestroyMessageBuffer(csound);
  }
  nBytes = sizeof(csMsgBuffer);
  if (!toStdOut) {
    nBytes += (size_t)16384;
  }
  pp = (csMsgBuffer *)malloc(nBytes);
  pp->mutex_ = csoundCreateMutex(0);
  pp->firstMsg = (csMsgStruct *)NULL;
  pp->lastMsg = (csMsgStruct *)NULL;
  pp->msgCnt = 0;
  if (!toStdOut) {
    pp->buf = (char *)pp + (int32_t)sizeof(csMsgBuffer);
    pp->buf[0] = (char)'\0';
  } else {
    pp->buf = (char *)NULL;
  }
  csound->message_buffer = (void *)pp;
  if (toStdOut) {
    csoundSetMessageCallback(csound, csoundMessageBufferCallback_2_);
  } else {
    csoundSetMessageCallback(csound, csoundMessageBufferCallback_1_);
  }
}

/**
 * Returns the first message from the buffer.
 */
#ifdef MSVC
const char  *csoundGetFirstMessage(CSOUND *csound)
#else
const char * /**/ csoundGetFirstMessage(CSOUND *csound)
#endif
{
  csMsgBuffer *pp = (csMsgBuffer *)csound->message_buffer;
  char *msg = NULL;

  if (pp && pp->msgCnt) {
    csoundLockMutex(pp->mutex_);
    if (pp->firstMsg)
      msg = &(pp->firstMsg->s[0]);
    csoundUnlockMutex(pp->mutex_);
  }
  return msg;
}

/**
 * Returns the attribute parameter (see msg_attr.h) of the first message
 * in the buffer.
 */

int32_t  csoundGetFirstMessageAttr(CSOUND *csound) {
  csMsgBuffer *pp = (csMsgBuffer *)csound->message_buffer;
  int32_t attr = 0;

  if (pp && pp->msgCnt) {
    csoundLockMutex(pp->mutex_);
    if (pp->firstMsg) {
      attr = pp->firstMsg->attr;
    }
    csoundUnlockMutex(pp->mutex_);
  }
  return attr;
}

/**
 * Removes the first message from the buffer.
 */

void  csoundPopFirstMessage(CSOUND *csound) {
  csMsgBuffer *pp = (csMsgBuffer *)csound->message_buffer;

  if (pp) {
    csMsgStruct *tmp;
    csoundLockMutex(pp->mutex_);
    tmp = pp->firstMsg;
    if (tmp) {
      pp->firstMsg = tmp->nxt;
      pp->msgCnt--;
      if (!pp->firstMsg)
        pp->lastMsg = (csMsgStruct *)0;
    }
    csoundUnlockMutex(pp->mutex_);
    if (tmp)
      free((void *)tmp);
  }
}

/**
 * Returns the number of pending messages in the buffer.
 */

int32_t  csoundGetMessageCnt(CSOUND *csound) {
  csMsgBuffer *pp = (csMsgBuffer *)csound->message_buffer;
  int32_t cnt = -1;

  if (pp) {
    csoundLockMutex(pp->mutex_);
    cnt = pp->msgCnt;
    csoundUnlockMutex(pp->mutex_);
  }
  return cnt;
}

/**
 * Releases all memory used by the message buffer.
 */

void  csoundDestroyMessageBuffer(CSOUND *csound) {
  csMsgBuffer *pp = (csMsgBuffer *)csound->message_buffer;
  if (!pp) {
    csound->Warning(csound, Str("csoundDestroyMessageBuffer: "
                                "Message buffer not allocated.\n"));
    return;
  }
  csMsgStruct *msg = pp->firstMsg;
  while (msg) {
    csMsgStruct *tmp = msg;
    msg = tmp->nxt;
    free(tmp);
  }
  csound->message_buffer = NULL;
  csoundSetMessageCallback(csound, NULL);
  while (csoundGetMessageCnt(csound) > 0) {
    csoundPopFirstMessage(csound);
  }
  csoundDestroyMutex(pp->mutex_);
  free((void *)pp);
}

static void csoundMessageBufferCallback_1_(CSOUND *csound, int32_t attr,
                                           const char *fmt, va_list args) {
  csMsgBuffer *pp = (csMsgBuffer *)csound->message_buffer;
  csMsgStruct *p;
  int32_t len;
  size_t capacity = pp->buf ? 16384 : 0;
  va_list args_copy;

  csoundLockMutex(pp->mutex_);
  va_copy(args_copy, args);
  len = vsnprintf(pp->buf, capacity, fmt, args_copy);
  va_end(args_copy);
  if (UNLIKELY(len < 0)) {
    csoundUnlockMutex(pp->mutex_);
    return;
  }
  p = (csMsgStruct *)malloc(sizeof(csMsgStruct) + (size_t)len);
  if (UNLIKELY(p == NULL)) {
    csoundUnlockMutex(pp->mutex_);
    return;
  }
  p->nxt = (csMsgStruct *)NULL;
  p->attr = attr;
  if ((size_t)len < capacity)
    memcpy(p->s, pp->buf, (size_t)len + 1);
  else {
    va_copy(args_copy, args);
    vsnprintf(p->s, (size_t)len + 1, fmt, args_copy);
    va_end(args_copy);
  }
  if (pp->firstMsg == (csMsgStruct *)0) {
    pp->firstMsg = p;
  } else {
    pp->lastMsg->nxt = p;
  }
  pp->lastMsg = p;
  pp->msgCnt++;
  csoundUnlockMutex(pp->mutex_);
}

static void csoundMessageBufferCallback_2_(CSOUND *csound, int32_t attr,
                                           const char *fmt, va_list args) {
  va_list args_copy;

  va_copy(args_copy, args);
  switch (attr & CSOUNDMSG_TYPE_MASK) {
  case CSOUNDMSG_ERROR:
  case CSOUNDMSG_REALTIME:
  case CSOUNDMSG_WARNING:
  case CSOUNDMSG_INFO:
    vfprintf(stderr, fmt, args_copy);
    break;
  default:
    vfprintf(stdout, fmt, args_copy);
  }
  va_end(args_copy);
  /* A failed console write must not affect the buffered message's size. */
  csoundMessageBufferCallback_1_(csound, attr, fmt, args);
}
