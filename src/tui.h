#pragma once

#include "chatdb/chatdb.h"
#include "chatdb/contacts.h"

// run_tui shows the chats, the open chat's messages and a message being
// written on the terminal, full screen, until the user quits. It reads db and
// sends on threads of their own, so neither freezes it. interrupted is
// whether a Ctrl-C or a signal ended it rather than q. A message still being
// sent then is finished once the terminal is back, and its failure is the
// error.
[[nodiscard]] Error run_tui(ChatDb *db, const Contacts *contacts, bool *interrupted, Err *err);
