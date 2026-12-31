/* Keeps macOS's MIDIServer running for the CoreMIDI tests: opens a client,
   writes '+' and holds the client until its standard input closes. See
   coremidi_server.h. */

#include <CoreMIDI/CoreMIDI.h>
#include <unistd.h>

int main(void)
{
  MIDIClientRef client = 0;
  char c = '+';
  if (MIDIClientCreate(CFSTR("csound unittests holder"), NULL, NULL,
                       &client) != noErr)
    return 1;
  if (write(STDOUT_FILENO, &c, 1) != 1)
    return 1;
  while (read(STDIN_FILENO, &c, 1) > 0)
    ;
  MIDIClientDispose(client);
  return 0;
}
