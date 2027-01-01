// SendEmail.h -- upstream's e-mail mode (-seml, "Compress and email..."): a
// new message of the user's e-mail program with the archive attached.
// Upstream asks for one through MAPI (Update.cpp); here xdg-email does it.

#ifndef Z7QT_SEND_EMAIL_H
#define Z7QT_SEND_EMAIL_H

#include "7zip/UI/Common/Update.h"

// Once the archive is made. Shows what goes wrong, and returns false then.
bool SendByEmail(const CUpdateOptions &options);

#endif
