#pragma once

#include "mc/core/error.h"
#include "mc/text/str.h"

// typedstream_text extracts the text of a Messages body, the NSAttributedString
// that message.attributedBody holds as an NSArchiver typedstream. It reads only
// the first string, which is the message text, and ignores the attributes.
// *text points into blob. A blob that is not a typedstream, is cut short or
// whose text is not UTF-8 gives ERR_PARSE.
[[nodiscard]] Error typedstream_text(String blob, String *text, Err *err);
