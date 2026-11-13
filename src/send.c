#include "send.h"

#include "mc/platform/platform.h"

// Messages.app can take a while to launch before it answers.
enum { SEND_TIMEOUT_MS = 30000 };

static const char SEND_SCRIPT[] = "on run argv\n"
                                  "    tell application \"Messages\"\n"
                                  "        set targetService to 1st account whose service type = iMessage\n"
                                  "        send (item 2 of argv) to participant (item 1 of argv) of targetService\n"
                                  "    end tell\n"
                                  "end run\n";

// osascript's error for an Apple event the user has not allowed.
static const char AUTOMATION_DENIED[] = "-1743";
static const char AUTOMATION_HINT[] =
    "allow your terminal to control Messages in System Settings > Privacy & Security > Automation";

// run_applescript runs script with arguments as its argv. The "--" ends
// osascript's options, so an argument such as "-e ..." stays an argument.
[[nodiscard]] static Error run_applescript(Arena *arena, const char *script, StringList arguments, String *output,
                                           Err *err)
{
    StringList argv = { 0 };
    strlist_push(arena, &argv, S("/usr/bin/osascript"));
    strlist_push(arena, &argv, S("-e"));
    strlist_push(arena, &argv, S(script));
    strlist_push(arena, &argv, S("--"));
    strlist_push_all(arena, &argv, arguments);
    ProcessResult result;
    Error error = process_run_timeout(arena, argv, (String){ 0 }, SEND_TIMEOUT_MS, &result, err);
    if (error != ERR_OK) {
        return err_wrap(err, error, "osascript");
    }
    String message = str_trim(result.stderr_text);
    if (result.exit_code != 0 && str_contains(message, S(AUTOMATION_DENIED))) {
        return err_set(err, ERR_PLATFORM, "%.*s; %s", (int)message.len, message.data, AUTOMATION_HINT);
    }
    if (result.exit_code != 0) {
        return err_set(err, ERR_PLATFORM, "osascript: %.*s", (int)message.len, message.data);
    }
    *output = str_trim(result.stdout_text);
    return ERR_OK;
}

Error message_send(Arena *arena, String to, String text, Err *err)
{
    if (to.len == 0 || text.len == 0) {
        return err_set(err, ERR_INVALID_ARGUMENT, "a recipient and a text are needed");
    }
    StringList arguments = { 0 };
    strlist_push(arena, &arguments, to);
    strlist_push(arena, &arguments, text);
    String output;
    return run_applescript(arena, SEND_SCRIPT, arguments, &output, err);
}
